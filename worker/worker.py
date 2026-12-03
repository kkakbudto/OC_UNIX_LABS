import json
import os
import signal
import socket
import sys
import threading
import time
from datetime import datetime, timezone

import redis


BROKER_HOST = os.getenv("BROKER_HOST", "broker")
BROKER_PORT = int(os.getenv("BROKER_PORT", "6379"))
HEARTBEAT_INTERVAL = float(os.getenv("HEARTBEAT_INTERVAL", "3"))
HEARTBEAT_TTL = int(os.getenv("HEARTBEAT_TTL", "10"))
SEND_DELAY_SEC = float(os.getenv("SEND_DELAY_MS", "150")) / 1000.0

WORKER_ID = socket.gethostname()
STARTED_AT = datetime.now(timezone.utc).isoformat()

stop_event = threading.Event()
state_lock = threading.Lock()
worker_state = {
    "status": "idle",
    "current_notification": None,
    "sent_count": 0,
}


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).isoformat()


def log(message: str) -> None:
    print(f"[{utc_now_iso()}] [worker:{WORKER_ID}] {message}", flush=True)


def handle_signal(signum, _frame) -> None:
    log(f"Получен сигнал {signum}, выполняется корректное завершение...")
    stop_event.set()


def make_redis_client() -> redis.Redis:
    return redis.Redis(
        host=BROKER_HOST,
        port=BROKER_PORT,
        decode_responses=True,
        socket_connect_timeout=5,
        socket_timeout=10,
    )


def publish_heartbeat(client: redis.Redis) -> None:
    sent_count = int(client.hget("stats:workers", WORKER_ID) or 0)
    with state_lock:
        worker_state["sent_count"] = sent_count
        snapshot = {
            "worker_id": WORKER_ID,
            "pid": os.getpid(),
            "status": worker_state["status"],
            "current_notification": worker_state["current_notification"],
            "sent_count": sent_count,
            "started_at": STARTED_AT,
            "last_seen": utc_now_iso(),
        }
    client.setex(
        f"worker:heartbeat:{WORKER_ID}",
        HEARTBEAT_TTL,
        json.dumps(snapshot, ensure_ascii=False),
    )


def heartbeat_loop() -> None:
    client = make_redis_client()
    while not stop_event.is_set():
        try:
            publish_heartbeat(client)
        except redis.RedisError as exc:
            log(f"Ошибка отправки heartbeat: {exc}")
        stop_event.wait(HEARTBEAT_INTERVAL)

    try:
        client.delete(f"worker:heartbeat:{WORKER_ID}")
    except redis.RedisError:
        pass
    finally:
        client.close()


def process_notification(client: redis.Redis, notif_id: str) -> None:
    notif_key = f"notification:{notif_id}"
    data = client.hgetall(notif_key)
    if not data:
        log(f"Уведомление {notif_id} не найдено в брокере, пропуск.")
        return

    recipient = data.get("recipient", "unknown")

    with state_lock:
        worker_state["status"] = "busy"
        worker_state["current_notification"] = notif_id

    try:
        publish_heartbeat(client)
    except redis.RedisError:
        pass

    client.hset(
        notif_key,
        mapping={
            "status": "sending",
            "worker_id": WORKER_ID,
            "started_at": utc_now_iso(),
        },
    )

    started_perf = time.perf_counter()
    try:
        if SEND_DELAY_SEC > 0:
            time.sleep(SEND_DELAY_SEC)

        duration_ms = round((time.perf_counter() - started_perf) * 1000, 2)

        pipe = client.pipeline()
        pipe.hset(
            notif_key,
            mapping={
                "status": "sent",
                "worker_id": WORKER_ID,
                "sent_at": utc_now_iso(),
                "duration_ms": str(duration_ms),
                "error": "",
            },
        )
        pipe.expire(notif_key, 3600)
        pipe.hincrby("stats:workers", WORKER_ID, 1)
        pipe.incr("stats:total_sent")
        pipe.incrbyfloat("stats:total_duration_ms", duration_ms)
        results = pipe.execute()

        with state_lock:
            worker_state["sent_count"] = int(results[2])

        log(f"Уведомление {notif_id} для '{recipient}' отправлено за {duration_ms} мс")
    except Exception as exc:
        duration_ms = round((time.perf_counter() - started_perf) * 1000, 2)
        pipe = client.pipeline()
        pipe.hset(
            notif_key,
            mapping={
                "status": "failed",
                "worker_id": WORKER_ID,
                "sent_at": utc_now_iso(),
                "duration_ms": str(duration_ms),
                "error": str(exc),
            },
        )
        pipe.expire(notif_key, 3600)
        pipe.incr("stats:total_failed")
        pipe.execute()
        log(f"Ошибка отправки уведомления {notif_id}: {exc}")
    finally:
        with state_lock:
            worker_state["status"] = "idle"
            worker_state["current_notification"] = None
        try:
            publish_heartbeat(client)
        except redis.RedisError:
            pass


def main() -> int:
    signal.signal(signal.SIGTERM, handle_signal)
    signal.signal(signal.SIGINT, handle_signal)

    log(f"Запуск воркера рассылки, брокер {BROKER_HOST}:{BROKER_PORT}")

    client = make_redis_client()
    while not stop_event.is_set():
        try:
            client.ping()
            break
        except redis.RedisError as exc:
            log(f"Ожидание доступности брокера: {exc}")
            stop_event.wait(2)

    if stop_event.is_set():
        client.close()
        return 0

    hb_thread = threading.Thread(target=heartbeat_loop, daemon=True)
    hb_thread.start()
    log("Готов к обработке очереди queue:notifications")

    while not stop_event.is_set():
        try:
            item = client.blpop("queue:notifications", timeout=2)
            if item is None:
                continue
            _, notif_id = item
            process_notification(client, notif_id)
        except redis.RedisError as exc:
            log(f"Потеряна связь с брокером: {exc}. Повтор через 2 с...")
            stop_event.wait(2)

    try:
        client.delete(f"worker:heartbeat:{WORKER_ID}")
    except redis.RedisError:
        pass
    client.close()
    log("Воркер остановлен.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

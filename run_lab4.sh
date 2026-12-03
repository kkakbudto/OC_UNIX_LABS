#!/bin/sh
set -u

PORT="${MANAGER_PORT:-8080}"
BASE_URL="http://localhost:${PORT}"

compose_cmd() {
    if docker compose version >/dev/null 2>&1; then
        docker compose "$@"
    elif command -v docker-compose >/dev/null 2>&1; then
        docker-compose "$@"
    else
        echo "ОШИБКА: Не найден ни 'docker compose', ни 'docker-compose'." >&2
        exit 1
    fi
}

require_curl() {
    if ! command -v curl >/dev/null 2>&1; then
        echo "ОШИБКА: Для этой команды требуется утилита curl." >&2
        exit 1
    fi
}

print_usage() {
    echo "Использование:"
    echo "  $0 up [N]       — собрать образы и запустить стек с N воркерами (по умолчанию 3)"
    echo "  $0 <N>          — то же, что '$0 up N'"
    echo "  $0 scale <N>    — изменить число реплик воркеров на лету до N"
    echo "  $0 demo [K]     — отправить пакет из K задач (по умолчанию 20) и показать балансировку"
    echo "  $0 status       — показать состояние контейнеров и статистику сервиса"
    echo "  $0 logs [svc]   — показать логи всех сервисов или выбранного (broker/manager/worker)"
    echo "  $0 stop         — остановить и удалить контейнеры и сеть"
    echo "  $0 clean        — остановить стек, удалить том брокера и локальные образы"
}

is_positive_int() {
    case "$1" in
        ""|*[!0-9]*)
            return 1
            ;;
    esac
    [ "$1" -ge 1 ]
}

validate_positive_int() {
    if ! is_positive_int "$1"; then
        echo "ОШИБКА: Ожидалось целое положительное число >= 1, получено: '$1'" >&2
        exit 1
    fi
}

wait_manager_ready() {
    if ! command -v curl >/dev/null 2>&1; then
        return 0
    fi
    i=0
    while [ "$i" -lt 20 ]; do
        if curl -fsS "${BASE_URL}/api/health" >/dev/null 2>&1; then
            return 0
        fi
        sleep 1
        i=$((i + 1))
    done
    echo "ПРЕДУПРЕЖДЕНИЕ: manager не ответил на ${BASE_URL}/api/health за 20 с." >&2
}

run_demo() {
    require_curl
    count="${1:-20}"
    validate_positive_int "$count"

    if ! curl -fsS "${BASE_URL}/api/health" >/dev/null 2>&1; then
        echo "ОШИБКА: Сервис недоступен по адресу ${BASE_URL}. Сначала запустите '$0 up'." >&2
        exit 1
    fi

    echo "Отправка пакета из ${count} уведомлений..."
    resp=$(curl -fsS -X POST "${BASE_URL}/api/notifications/batch" \
        -H "Content-Type: application/json" \
        -d "{\"count\":${count},\"recipient_prefix\":\"user\",\"message\":\"Тестовое уведомление\"}")
    echo "Ответ manager: $resp"

    echo "Ожидание завершения рассылки всех уведомлений..."
    i=0
    while [ "$i" -lt 60 ]; do
        stats=$(curl -fsS "${BASE_URL}/api/stats")
        qlen=$(printf '%s' "$stats" | sed -n 's/.*"queue_length": *\([0-9]*\).*/\1/p')
        busy=$(printf '%s' "$stats" | grep -o '"status": *"busy"' | wc -l | tr -d ' ')
        if [ "${qlen:-1}" = "0" ] && [ "${busy:-0}" = "0" ]; then
            break
        fi
        sleep 1
        i=$((i + 1))
    done

    echo ""
    echo "Статистика распределения нагрузки по репликам:"
    curl -fsS "${BASE_URL}/api/stats"
    echo ""
}

start_stack() {
    count="$1"
    validate_positive_int "$count"
    echo "Сборка и запуск микросервисного стека (воркеров: $count)..."
    compose_cmd up -d --build --scale worker="$count"
    wait_manager_ready
    echo "Стек запущен. HTTP API: ${BASE_URL}"
    compose_cmd ps
}

case "${1:-}" in
    up)
        start_stack "${2:-3}"
        ;;
    scale)
        COUNT="${2:-}"
        validate_positive_int "$COUNT"
        echo "Масштабирование сервиса worker до $COUNT реплик..."
        compose_cmd up -d --no-recreate --scale worker="$COUNT"
        compose_cmd ps
        ;;
    demo)
        run_demo "${2:-20}"
        ;;
    status)
        compose_cmd ps
        if command -v curl >/dev/null 2>&1; then
            echo ""
            echo "Статистика сервиса (${BASE_URL}/api/stats):"
            curl -fsS "${BASE_URL}/api/stats" || echo "API недоступен"
            echo ""
        fi
        ;;
    logs)
        shift
        compose_cmd logs -f "$@"
        ;;
    stop)
        echo "Остановка и удаление контейнеров..."
        compose_cmd down
        ;;
    clean)
        echo "Полная очистка контейнеров, тома брокера и локальных образов..."
        compose_cmd down -v --rmi local
        ;;
    ""|-h|--help|help)
        print_usage
        exit 0
        ;;
    *)
        if is_positive_int "$1"; then
            start_stack "$1"
        else
            print_usage
            exit 1
        fi
        ;;
esac

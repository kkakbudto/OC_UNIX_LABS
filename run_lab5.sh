#!/bin/sh
set -u

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MOD_NAME="devzero_blk"
MOD_FILE="${SCRIPT_DIR}/${MOD_NAME}.ko"
DEV_NAME="devzero"
DEV_PATH="/dev/${DEV_NAME}"
SYS_BLOCK="/sys/block/${DEV_NAME}"

print_usage() {
    echo "Использование:"
    echo "  $0 build           — собрать модуль ядра ${MOD_NAME}.ko"
    echo "  $0 load [size_mb]  — загрузить модуль (по умолчанию 1024 МиБ)"
    echo "  $0 unload          — выгрузить модуль из ядра"
    echo "  $0 test [size_mb]  — собрать, загрузить, проверить чтение/запись и показать результат"
    echo "  $0 status          — показать состояние модуля и блочного устройства ${DEV_PATH}"
    echo "  $0 clean           — выгрузить модуль (если загружен) и очистить артефакты сборки"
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

run_root() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@"
    elif command -v sudo >/dev/null 2>&1; then
        sudo "$@"
    else
        echo "ОШИБКА: Требуются права root (или утилита sudo) для выполнения: $*" >&2
        exit 1
    fi
}

is_loaded() {
    grep -q "^${MOD_NAME} " /proc/modules 2>/dev/null
}

wait_device_ready() {
    i=0
    while [ "$i" -lt 10 ]; do
        if [ -b "$DEV_PATH" ]; then
            return 0
        fi
        sleep 1
        i=$((i + 1))
    done
    echo "ОШИБКА: Блочное устройство ${DEV_PATH} не появилось после загрузки модуля." >&2
    return 1
}

do_build() {
    echo "Сборка модуля ядра ${MOD_NAME}..."
    make -C "$SCRIPT_DIR" all
}

do_load() {
    size_arg="${1:-}"
    if [ -n "$size_arg" ]; then
        validate_positive_int "$size_arg"
    fi

    if is_loaded; then
        echo "Модуль ${MOD_NAME} уже загружен."
        return 0
    fi

    if [ ! -f "$MOD_FILE" ]; then
        do_build
    fi

    if [ -n "$size_arg" ]; then
        echo "Загрузка модуля ${MOD_NAME}.ko (size_mb=${size_arg})..."
        run_root insmod "$MOD_FILE" "size_mb=${size_arg}"
    else
        echo "Загрузка модуля ${MOD_NAME}.ko..."
        run_root insmod "$MOD_FILE"
    fi

    wait_device_ready
    echo "Устройство готово: ${DEV_PATH}"
}

do_unload() {
    if ! is_loaded; then
        echo "Модуль ${MOD_NAME} не загружен."
        return 0
    fi

    echo "Выгрузка модуля ${MOD_NAME}..."
    run_root rmmod "$MOD_NAME"
}

do_status() {
    if is_loaded; then
        echo "Модуль ${MOD_NAME}: ЗАГРУЖЕН"
        grep "^${MOD_NAME} " /proc/modules
    else
        echo "Модуль ${MOD_NAME}: НЕ ЗАГРУЖЕН"
    fi

    echo ""
    if [ -b "$DEV_PATH" ]; then
        ls -l "$DEV_PATH"
    else
        echo "Устройство ${DEV_PATH} отсутствует."
    fi

    if [ -d "$SYS_BLOCK" ]; then
        sectors=$(cat "${SYS_BLOCK}/size" 2>/dev/null || echo "?")
        ro_flag=$(cat "${SYS_BLOCK}/ro" 2>/dev/null || echo "?")
        echo "sysfs size (секторов по 512 Б): ${sectors}"
        echo "sysfs ro (только чтение):      ${ro_flag}"
    fi

    echo ""
    echo "Запись в /proc/devices:"
    grep " ${DEV_NAME}\$" /proc/devices 2>/dev/null || echo "  (не зарегистрировано)"

    echo ""
    echo "Последние сообщения ядра:"
    if run_root dmesg 2>/dev/null | grep "${MOD_NAME}:" | tail -n 10; then
        :
    else
        echo "  (нет сообщений или недостаточно прав для dmesg)"
    fi
}

cleanup_test() {
    rm -f "${tmp_ref:-}" "${tmp_got:-}"
    if [ "${loaded_by_test:-0}" -eq 1 ] && is_loaded; then
        echo ""
        do_unload || true
    fi
}

do_test() {
    size_arg="${1:-}"
    loaded_by_test=0
    tmp_ref=""
    tmp_got=""

    if [ -n "$size_arg" ]; then
        validate_positive_int "$size_arg"
        if is_loaded; then
            echo "ОШИБКА: Модуль ${MOD_NAME} уже загружен. Выгрузите его (./run_lab5.sh unload) перед тестом с size_mb=${size_arg}." >&2
            exit 1
        fi
    fi

    trap cleanup_test EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM

    do_build

    if ! is_loaded; then
        do_load "$size_arg"
        loaded_by_test=1
    fi

    if [ ! -b "$DEV_PATH" ]; then
        echo "ОШИБКА: ${DEV_PATH} не является блочным устройством." >&2
        exit 1
    fi

    echo ""
    echo "1. Проверка параметров устройства (${DEV_PATH}):"
    ro_flag=$(cat "${SYS_BLOCK}/ro" 2>/dev/null || echo "?")
    sectors=$(cat "${SYS_BLOCK}/size" 2>/dev/null || echo "?")
    echo "   Секторов (512 Б): ${sectors}, режим ro: ${ro_flag}"
    if [ "$ro_flag" != "1" ]; then
        echo "ОШИБКА: Ожидалось ro=1, получено ro=${ro_flag}" >&2
        exit 1
    fi

    echo ""
    echo "2. Проверка блочного чтения (1 МиБ, сравнение с /dev/zero):"
    tmp_ref=$(mktemp)
    tmp_got=$(mktemp)
    dd if=/dev/zero bs=4096 count=256 > "$tmp_ref" 2>/dev/null
    run_root dd if="$DEV_PATH" bs=4096 count=256 > "$tmp_got" 2>/dev/null
    if cmp -s "$tmp_ref" "$tmp_got"; then
        echo "   УСПЕХ: 1 МиБ прочитан, все байты равны 0x00."
    else
        echo "ОШИБКА: Прочитанные данные не совпадают с нулями!" >&2
        exit 1
    fi
    rm -f "$tmp_ref" "$tmp_got"
    tmp_ref=""
    tmp_got=""

    echo ""
    echo "3. Проверка побайтового чтения невыровненного фрагмента (123 байта):"
    tmp_ref=$(mktemp)
    tmp_got=$(mktemp)
    dd if=/dev/zero bs=123 count=1 > "$tmp_ref" 2>/dev/null
    run_root dd if="$DEV_PATH" bs=123 count=1 > "$tmp_got" 2>/dev/null
    if [ "$(wc -c < "$tmp_got")" -eq 123 ] && cmp -s "$tmp_ref" "$tmp_got"; then
        echo "   УСПЕХ: 123 байта прочитаны корректно, все равны 0x00."
    else
        echo "ОШИБКА: Несовпадение при невыровненном чтении!" >&2
        exit 1
    fi
    rm -f "$tmp_ref" "$tmp_got"
    tmp_ref=""
    tmp_got=""

    echo ""
    echo "4. Проверка запрета записи в устройство ${DEV_PATH}:"
    if run_root dd if=/dev/zero of="$DEV_PATH" bs=512 count=1 >/dev/null 2>&1; then
        echo "ОШИБКА: Запись в ${DEV_PATH} не была отклонена!" >&2
        exit 1
    else
        echo "   УСПЕХ: Операция записи ожидаемо отклонена."
    fi

    echo ""
    echo "5. Сообщения ядра:"
    run_root dmesg 2>/dev/null | grep "${MOD_NAME}:" | tail -n 5 || true

    if [ "$loaded_by_test" -eq 1 ]; then
        echo ""
        do_unload
        loaded_by_test=0
        echo "Лог выгрузки:"
        run_root dmesg 2>/dev/null | grep "${MOD_NAME}:" | tail -n 3 || true
    fi

    trap - EXIT INT TERM
}

do_clean() {
    if is_loaded; then
        do_unload
    fi
    echo "Очистка файлов сборки..."
    make -C "$SCRIPT_DIR" clean
}

case "${1:-}" in
    build)
        do_build
        ;;
    load)
        do_load "${2:-}"
        ;;
    unload)
        do_unload
        ;;
    test)
        do_test "${2:-}"
        ;;
    status)
        do_status
        ;;
    clean)
        do_clean
        ;;
    ""|-h|--help|help)
        print_usage
        exit 0
        ;;
    *)
        print_usage
        exit 1
        ;;
esac

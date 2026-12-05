#!/bin/sh
#
# alarmd-uninstall: remove an installed alarmd, its systemd unit and runtime
# sockets. Configuration, state and logs are kept unless --purge is given.
#
# Usage:
#   sudo alarmd-uninstall [--prefix /usr/local] [--purge] [--yes] [--dry-run]
#
set -u

PREFIX=""
PURGE=0
ASSUME_YES=0
DRY_RUN=0

usage() {
    cat <<EOF
Usage: $0 [options]

  --prefix PATH   install prefix (default: derived from /usr/local/sbin)
  --purge         also remove /usr/local/etc/alarmd.conf, /etc/alarmd.conf,
                  /var/lib/alarmd and /var/log/alarmd
  -y, --yes       do not ask for confirmation
  -n, --dry-run   print what would be removed, do nothing
  -h, --help      show this help
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --purge)
            PURGE=1
            ;;
        -y|--yes)
            ASSUME_YES=1
            ;;
        -n|--dry-run)
            DRY_RUN=1
            ;;
        --prefix)
            shift
            if [ $# -eq 0 ]; then
                echo "ERROR: --prefix needs a path" >&2
                exit 2
            fi
            PREFIX=$1
            ;;
        --prefix=*)
            PREFIX=${1#--prefix=}
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
    shift
done

if [ -z "$PREFIX" ]; then
    self_dir=$(CDPATH= cd "$(dirname "$0")" && pwd)
    if [ "$(basename "$self_dir")" = "sbin" ]; then
        PREFIX=$(dirname "$self_dir")
    else
        PREFIX=/usr/local
    fi
fi

# Normalize a trailing slash, but never allow the root directory.
if [ "$PREFIX" != "/" ]; then
    PREFIX=${PREFIX%/}
fi
case "$PREFIX" in
    /)
        echo "ERROR: refusing to uninstall from /" >&2
        exit 1
        ;;
    /*)
        ;;
    *)
        echo "ERROR: prefix must be absolute: $PREFIX" >&2
        exit 1
        ;;
esac

if [ "$DRY_RUN" -eq 0 ] && [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: run as root (sudo $0)" >&2
    exit 1
fi

UNIT_SYSTEM="$PREFIX/lib/systemd/system/alarmd.service"
UNIT_ETC="/etc/systemd/system/alarmd.service"
UNIT_WANTS="/etc/systemd/system/multi-user.target.wants/alarmd.service"
BIN_ALARMD="$PREFIX/bin/alarmd"
BIN_ALARMCTL="$PREFIX/bin/alarmctl"
SELF_BIN="$PREFIX/sbin/alarmd-uninstall"
DOCDIR="$PREFIX/share/doc/alarmd"
CONF_PREFIX="$PREFIX/etc/alarmd.conf"
CONF_ETC="/etc/alarmd.conf"
STATE_DIR="/var/lib/alarmd"
LOG_DIR="/var/log/alarmd"
SOCK_CTL="/run/alarmd.sock"
SOCK_CLI="/run/alarmd/client.sock"
PIDFILE="/run/alarmd.pid"
RUN_DIR="/run/alarmd"

say() {
    printf '%s\n' "$*"
}

run() {
    if [ "$DRY_RUN" -eq 1 ]; then
        say "[dry] $*"
    else
        "$@"
    fi
}

remove_file() {
    if [ "$DRY_RUN" -eq 1 ]; then
        say "[dry] rm -f $1"
    elif [ -e "$1" ] || [ -L "$1" ]; then
        rm -f "$1"
    fi
}

remove_tree() {
    if [ "$DRY_RUN" -eq 1 ]; then
        say "[dry] rm -rf $1"
    elif [ -e "$1" ]; then
        rm -rf "$1"
    fi
}

remove_empty_dir() {
    if [ "$DRY_RUN" -eq 1 ]; then
        say "[dry] rmdir $1"
    elif [ -d "$1" ]; then
        rmdir "$1" 2>/dev/null || true
    fi
}

say "alarmd uninstall"
say "  prefix: $PREFIX"
say "  purge:  $PURGE"

if [ "$DRY_RUN" -eq 0 ] && [ "$ASSUME_YES" -eq 0 ]; then
    printf 'Stop/disable alarmd and remove its binaries and unit? [y/N] '
    read -r answer || answer=
    case "$answer" in
        y|Y|yes|YES) ;;
        *)
            say "aborted"
            exit 1
            ;;
    esac
fi

# 1. systemd service
if command -v systemctl >/dev/null 2>&1; then
    run systemctl stop alarmd 2>/dev/null || true
    run systemctl disable alarmd 2>/dev/null || true
fi

# 2. manually started daemon (pidfile + comm check)
if [ -f "$PIDFILE" ]; then
    pid=$(cat "$PIDFILE" 2>/dev/null || true)
    case "$pid" in
        ''|*[!0-9]*)
            pid=
            ;;
    esac
    if [ -n "$pid" ] && [ -r "/proc/$pid/comm" ] &&
       [ "$(cat "/proc/$pid/comm" 2>/dev/null)" = "alarmd" ]; then
        run kill -TERM "$pid" 2>/dev/null || true
        if [ "$DRY_RUN" -eq 0 ]; then
            sleep 1
            if kill -0 "$pid" 2>/dev/null; then
                run kill -KILL "$pid" 2>/dev/null || true
            fi
        fi
    fi
fi

# 3. runtime files
remove_file "$SOCK_CTL"
remove_file "$SOCK_CLI"
remove_file "$PIDFILE"
remove_empty_dir "$RUN_DIR"

# 4. systemd units
remove_file "$UNIT_SYSTEM"
remove_file "$UNIT_ETC"
remove_file "$UNIT_WANTS"
if command -v systemctl >/dev/null 2>&1; then
    run systemctl daemon-reload 2>/dev/null || true
fi

# 5. binaries and documentation
remove_file "$BIN_ALARMD"
remove_file "$BIN_ALARMCTL"
# The docs directory is project-owned and contains README/TODO/LICENSE/skills.
remove_tree "$DOCDIR"
remove_file "$SELF_BIN"

# 6. configuration and data
if [ "$PURGE" -eq 1 ]; then
    remove_file "$CONF_PREFIX"
    remove_file "$CONF_ETC"
    remove_tree "$STATE_DIR"
    remove_tree "$LOG_DIR"
    say "removed config, state and logs"
else
    say "kept: $CONF_PREFIX"
    say "kept: $STATE_DIR"
    say "kept: $LOG_DIR"
    say "run with --purge to remove them"
fi

say "done"

# Copies everything in the data directory except logs and short-lived markers.
rm -rf "$R/tmp/carplay-settings" "$R/tmp/carplay-settings.tar"
if [ ! -d "$DATA" ]; then
    echo "@@none"
    exit 0
fi
umask 077
mkdir "$SAVED" || exit 1
n=0
for f in "$DATA"/* "$DATA"/.[!.]*; do
    [ -f "$f" ] || continue
    b=${f##*/}
    case "$b" in
        *.log|app-guard|bootguard|maintenance|update-pending|update-report.txt|last_run.txt) continue ;;
        role_swap.trial|role_swap.reset|settings-restart|ddp-needs-reboot|kombi-up) continue ;;
        .compat_probe.*|.*.restore) continue ;;
    esac
    if [ "$(wc -c < "$f")" -gt 4194304 ]; then
        echo "not saved, too large: $b"
        continue
    fi
    cp -p "$f" "$SAVED/$b" || exit 1
    n=$((n + 1))
done
if [ "$n" -eq 0 ]; then
    echo "@@none"
    exit 0
fi
(cd "$SAVED" && tar -cf "$SAVED.tar" .) || exit 1
echo "@@saved $n $(digest "$SAVED.tar")"

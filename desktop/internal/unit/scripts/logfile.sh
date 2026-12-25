[ -f "$LOGFILE" ] || exit 44
size=$(($(wc -c < "$LOGFILE") + 0))
if [ "$size" -gt "$LOGMAX" ]; then
    echo "@@cut"
    dd if="$LOGFILE" bs=1024 skip=$(((size - LOGMAX) / 1024 + 1)) 2>/dev/null
else
    echo "@@all"
    cat "$LOGFILE"
fi

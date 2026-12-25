echo "date: $(date -u 2>/dev/null)"
echo "uname: $(uname -a 2>/dev/null)"
echo "uptime: $(uptime 2>/dev/null)"
echo
df -k 2>&1
echo
if [ -d "$DATA" ]; then
    ls -la "$DATA"
else
    echo "no CarPlay data directory"
fi
exit 0

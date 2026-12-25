echo "arch=$(uname -m 2>/dev/null)"
[ -d "$R/opt/hmi" ] && echo "hmi=1"
if [ -r "$R/etc/version" ]; then
    line=
    IFS= read -r line < "$R/etc/version" || :
    echo "firmware=$line"
fi
have_install && echo "installed=1"
[ -f "$BACKUP/uninstall.sh" ] && echo "backup=1"
job_running && echo "job=1"
exit 0

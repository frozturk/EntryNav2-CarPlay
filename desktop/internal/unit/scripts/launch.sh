# Starts the job script, which arrives on stdin, so that it does not depend on this connection.
give_up() {
    rm -rf "$R/tmp/carplay-installer.lock"
    echo "@@short"
    exit 1
}
if ! mkdir "$LOCK" 2>/dev/null; then
    if job_running; then
        echo "@@busy"
        exit 0
    fi
    # The job that made this lock is gone. Move it away first: only one starter can do that.
    old=$(lock_pid)
    dead=$LOCK.$$
    if ! mv "$LOCK" "$dead" 2>/dev/null; then
        echo "@@busy"
        exit 0
    fi
    if [ "$(cat "$dead/pid" 2>/dev/null)" != "$old" ]; then
        # Another starter was faster and this is its new lock.
        mv "$dead" "$LOCK"
        echo "@@busy"
        exit 0
    fi
    rm -f "$dead/pid"
    rmdir "$dead"
    if ! mkdir "$LOCK" 2>/dev/null; then
        echo "@@busy"
        exit 0
    fi
fi
rm -rf "$R/tmp/carplay-installer"
(umask 077; mkdir "$JOB" && cat > "$JOB/job.sh") || give_up
# A shorter file means that the connection broke while the script was sent.
[ "$(wc -c < "$JOB/job.sh")" -eq "$JOB_SIZE" ] || give_up
echo "$JOB_ID" > "$JOB/id"
(
    trap '' HUP INT TERM
    cd /
    exec sh "$JOB/job.sh" "$JOB_ACTION" "$JOB_KEEP"
) </dev/null >"$JOB/log" 2>&1 &
pid=$!
(echo "$pid" > "$LOCK/pid") 2>/dev/null || :
# systemd can stop every process of a login when it ends, so leave that group.
if [ -z "$R" ] && [ -w /sys/fs/cgroup/systemd/tasks ]; then
    (echo "$pid" > /sys/fs/cgroup/systemd/tasks) 2>/dev/null || :
fi
echo "@@started"
exit 0

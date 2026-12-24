rm -f "$R/tmp/carplay-upload.tar.gz"
(umask 077; cat > "$ARCHIVE") || exit 1
digest "$ARCHIVE"

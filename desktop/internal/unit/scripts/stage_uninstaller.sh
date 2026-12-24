rm -rf "$R/tmp/carplay-stage"
mkdir -p "$STAGE/deploy" || exit 1
cat > "$STAGE/deploy/uninstall.sh" || exit 1
digest "$STAGE/deploy/uninstall.sh"

rm -rf "$R/tmp/carplay-stage"
mkdir "$STAGE" || exit 1
tar -xzf "$ARCHIVE" -C "$STAGE" || exit 1
rm -f "$R/tmp/carplay-upload.tar.gz"
chmod 0755 "$STAGE/install-root/opt/carplay/carplayd"

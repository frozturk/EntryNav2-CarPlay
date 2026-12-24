# Old uploads would make the numbers wrong. They are ours and are sent again for every operation.
rm -rf "$R/tmp/carplay-stage" "$R/tmp/carplay-upload.tar.gz" "$R/tmp/carplay-settings.tar"
echo "@@tmp"
df -k "$R/tmp"
echo "@@root"
df -k "$R/"
echo "@@data"
df -k "$R/var/local/data"
echo "@@used"
for p in "$R/$OPT_REL" "$R/$PLUGIN_REL" "$BACKUP"; do
    [ -d "$p" ] && du -sk "$p"
done
exit 0

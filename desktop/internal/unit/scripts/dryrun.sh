# install.sh refuses to run, even as a preview, while a manifest exists.
if have_install; then
    U=$(pick_uninstaller)
    if [ "$JOB_KEEP" = 1 ]; then
        sh "$U" --keep-data --dry-run </dev/null || exit 1
    else
        sh "$U" --dry-run </dev/null || exit 1
    fi
fi
if [ "$JOB_ACTION" = install ] && [ ! -f "$BACKUP/manifest.txt" ]; then
    sh "$STAGE/deploy/install.sh" --stage "$STAGE/install-root" --mode safe --dry-run </dev/null || exit 1
fi
exit 0

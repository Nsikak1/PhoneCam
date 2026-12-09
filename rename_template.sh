#!/usr/bin/env bash
# Rename the AndroidVFiveTemplate project.
# Usage (run from the project root):  ./rename_template.sh ng.name.nsikak.phonecam PhoneCam
set -euo pipefail

NEW_PKG="${1:?usage: $0 <new.package.id> <AppName>}"
APP_NAME="${2:?usage: $0 <new.package.id> <AppName>}"

OLD_PKG="ng.name.version5"
OLD_PATH="ng/name/version5"
NEW_PATH="${NEW_PKG//.//}"
IDENT="${APP_NAME//[^A-Za-z0-9]/}"      # PhoneCam -> used in Kotlin/theme names

[ -f settings.gradle.kts ] && [ -d app/src/main/java/$OLD_PATH ] || {
  echo "Run this from the template root (old package folder not found)."; exit 1; }

# 1. Move the package folders (main, test, androidTest)
for set in main test androidTest; do
  src="app/src/$set/java/$OLD_PATH"
  dst="app/src/$set/java/$NEW_PATH"
  [ -d "$src" ] || continue
  mkdir -p "$(dirname "$dst")"
  mv "$src" "$dst"
  # remove now-empty old parents (ng/name/version5 -> ng/name if empty, etc.)
  rmdir -p --ignore-fail-on-non-empty "app/src/$set/java/ng/name" 2>/dev/null || true
done

# 2. Replace text in source/config files
FILES=$(grep -rlE "ng\.name\.version5|Version5|Version 5|KidiesQuest" . \
  --include='*.kt' --include='*.kts' --include='*.xml' --include='.name' \
  --exclude-dir=.git --exclude-dir=build --exclude-dir=.artifacts)
for f in $FILES; do
  sed -i \
    -e "s/${OLD_PKG//./\\.}/${NEW_PKG}/g" \
    -e "s/Version5/${IDENT}/g" \
    -e "s/Version 5/${APP_NAME}/g" \
    -e "s/KidiesQuest/${APP_NAME}/g" "$f"
done

# 3. Report anything left over
echo "Leftover references (should be none outside .artifacts):"
grep -rnE "version5|Version5|Version 5|KidiesQuest" . \
  --exclude-dir=.git --exclude-dir=build --exclude-dir=.artifacts --exclude=rename_template.sh -I || echo "  none"
echo "Done. Next: ./gradlew clean assembleDebug"

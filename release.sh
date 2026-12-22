#!/usr/bin/env bash
# Tag a release and push it, which triggers the GitHub Actions
# release workflow (builds the firmware and publishes a Release).
#
# Usage: ./release.sh v1.0.2     (the leading v is optional)
#
# Run it inside either repo. It refuses to tag a dirty tree, a
# non-main branch, or a version that already exists.
set -euo pipefail

version="${1:-}"
if [ -z "$version" ]; then
  echo "Usage: $0 vX.Y.Z" >&2
  latest="$(git describe --tags --abbrev=0 2>/dev/null || echo none)"
  echo "Latest existing tag: $latest" >&2
  exit 1
fi
case "$version" in
  v*) ;;
  *) version="v$version" ;;
esac
if ! printf '%s' "$version" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+$'; then
  echo "Version must look like v1.0.2 (got: $version)" >&2
  exit 1
fi

cd "$(git rev-parse --show-toplevel)"

branch="$(git branch --show-current)"
if [ "$branch" != "main" ]; then
  echo "Not on main (on: ${branch:-detached HEAD}) — aborting." >&2
  exit 1
fi

if [ -n "$(git status --porcelain)" ]; then
  echo "Working tree is dirty — commit or stash first:" >&2
  git status --short >&2
  exit 1
fi

if git rev-parse "$version" >/dev/null 2>&1; then
  echo "Tag $version already exists locally — aborting." >&2
  exit 1
fi
if [ -n "$(git ls-remote --tags origin "refs/tags/$version")" ]; then
  echo "Tag $version already exists on origin — aborting." >&2
  exit 1
fi

echo "Pushing main..."
git push origin main

echo "Tagging $version (signed)..."
git tag -s "$version" -m "$version"

echo "Pushing tag $version — this triggers the release build..."
git push origin "$version"

remote="$(git remote get-url origin)"
repo="$(printf '%s' "$remote" | sed -E 's#^(git@github\.com:|https://github\.com/)##; s#\.git$##')"
echo "Done. Watch the build: https://github.com/$repo/actions"
echo "Release will appear at: https://github.com/$repo/releases/tag/$version"

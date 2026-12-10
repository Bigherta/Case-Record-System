#!/usr/bin/env bash
# Publish only the packages tested by this tag's workflow. Never replace a public release.
set -euo pipefail
tag=${GITHUB_REF_NAME:?}
export GH_REPO=${GITHUB_REPOSITORY:?}
[[ ${GITHUB_EVENT_NAME:?} == push && ${GITHUB_REF:?} == "refs/tags/$tag" && $tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]
commit=$(git rev-parse HEAD)
[[ $(gh api "repos/$GH_REPO/commits/$tag" --jq .sha) == "$commit" ]]

cd -- "${1:?Usage: publish-release.sh <downloaded artifact directory>}"
assets=(App.zip ArchiveDB-Linux-x86_64.tar.gz ArchiveDB-source.zip)
sha256sum -c SHA256SUMS  # manifest from the Linux build
[[ $(unzip -z ArchiveDB-source.zip | tail -n 1) == "$commit" ]]
sha256sum "${assets[@]}" > SHA256SUMS

verify=$(mktemp -d)
trap 'rm -r -- "$verify"' EXIT
verify_upload() {
    gh release download "$tag" --dir "$verify" --pattern 'App.zip' --pattern 'ArchiveDB-Linux-x86_64.tar.gz' \
        --pattern 'ArchiveDB-source.zip' --pattern 'SHA256SUMS'
    (cd "$verify" && sha256sum "${assets[@]}" | cmp - SHA256SUMS)
    [[ $(unzip -z "$verify/ArchiveDB-source.zip" | tail -n 1) == "$commit" ]]
}

if state=$(gh release view "$tag" --json isDraft --jq .isDraft); then
    if [[ $state == false ]]; then
        verify_upload
        echo "$tag has already been published and verified."
        exit 0
    fi
else
    gh release create "$tag" --draft --verify-tag --target "$commit" --title "ArchiveDB $tag" --generate-notes
fi
# A failed upload can be retried in the same draft. Make it public only after
# downloading and verifying the complete set, including the Windows installer.
gh release upload "$tag" "${assets[@]}" SHA256SUMS --clobber
verify_upload
cmp SHA256SUMS "$verify/SHA256SUMS"
gh release edit "$tag" --draft=false

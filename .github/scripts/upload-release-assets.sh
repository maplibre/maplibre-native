#!/bin/bash

# Uploads files to an existing GitHub release, one at a time, and retries failed uploads.
# An asset with the same name is replaced, so this can be run again for the same release.
#
# Requires GH_TOKEN (and GH_REPO outside of a checkout).

set -euo pipefail

if [ $# -lt 2 ]; then
  echo "Usage: $0 <tag> <file>..."
  exit 1
fi

tag=$1
shift

max_attempts=5

for file in "$@"; do
  if [ ! -f "$file" ]; then
    echo "::error::$file does not exist."
    exit 1
  fi
done

for file in "$@"; do
  attempt=1
  # The timeout turns a stalled upload into a failure that can be retried.
  until timeout 10m gh release upload "$tag" "$file" --clobber; do
    if [ "$attempt" -ge "$max_attempts" ]; then
      echo "::error::Failed to upload $file after $max_attempts attempts."
      exit 1
    fi
    echo "::warning::Uploading $file failed (attempt $attempt of $max_attempts), retrying."
    sleep $((attempt * 10))
    attempt=$((attempt + 1))
  done
  echo "Uploaded $file"
done

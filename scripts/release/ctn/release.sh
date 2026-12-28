#!/usr/bin/env bash
# ctn release, release: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" release ctn

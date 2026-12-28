#!/usr/bin/env bash
# ctx release, release: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" release ctx

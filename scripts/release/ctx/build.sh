#!/usr/bin/env bash
# ctx release, build: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" build ctx

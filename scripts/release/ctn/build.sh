#!/usr/bin/env bash
# ctn release, build: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" build ctn

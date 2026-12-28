#!/usr/bin/env bash
# ctx release, prepare: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" prepare ctx

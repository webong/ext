#!/usr/bin/env bash
# ctn release, prepare: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" prepare ctn

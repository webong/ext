# Pinned library releases

`ext` embeds every `<library>.citation.json` in this directory (`ext_pledge.citation.json`,
`ext_ledger.citation.json`, `ext_agenda.citation.json`) when it is configured. Each one is the
citation an `ext-pledge`, `ext-ledger` or `ext-agenda` release publishes: the URL and SHA-256 of
each platform's archive. When `ext` finds no
copy of a library locally, it downloads the archive the citation pins for its platform, checks the
hash and keeps the library in the user cache (see `../src/nativelib.cpp`).

Copy the citations from the releases whose `interface.json` matches the engine this `ext` is built
with. Do not edit them by hand. With no citation here, `ext` does not download and the guests it
starts are given only the libraries found beside it or named in the environment.

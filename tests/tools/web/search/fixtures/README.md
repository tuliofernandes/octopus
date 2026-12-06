# Recorded SearXNG shapes

Sanitized subsets of Lumy JSON captured on 2026-12-06 during the approved discovery:
`lumy-general.json` at 03:42:14.273979 UTC, query `Python programming language`;
`lumy-news.json` at 03:42:57.710701 UTC, query `latest artificial intelligence news`
with `category=news`, `time_range=day`, and language `en`.

Endpoint: https://search.lumy.live/search. Preserve original title/URL/content/date
and upstream error pairs for the first two results only. Null dates remain null.
The raw captures had 163 general and five news results. This subset tests mapping,
not current provider availability or factual verification of the news. Original
raw bodies and diagnostics are temporary; these minimal fixtures are durable.

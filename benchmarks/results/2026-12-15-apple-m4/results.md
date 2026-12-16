# Handler latency results

Nanoseconds. Values are medians of each run's p50/p99, not pooled percentiles.
See samples-summary.csv for every run and metadata.json for the environment.

| Case | p50 ns | p99 ns | p50 range across runs (ns) |
| --- | ---: | ---: | ---: |
| buy_duplicate_id | 9959 | 12542 | 9833–10166 |
| buy_insufficient_funds | 9833 | 12458 | 9833–10125 |
| buy_match_1 | 31625 | 35875 | 28666–31875 |
| buy_match_10 | 34000 | 36792 | 31250–34042 |
| buy_match_50 | 35666 | 39084 | 35541–35708 |
| buy_partial_resting_order | 32292 | 35917 | 29875–32625 |
| buy_partial_then_rest | 31458 | 35333 | 29959–31667 |
| buy_rest_1000_orders | 9916 | 12458 | 8917–10166 |
| buy_rest_empty | 10083 | 12625 | 9000–10125 |
| cancel_buy_head | 10167 | 12542 | 9958–10375 |
| cancel_buy_middle | 10250 | 12625 | 9917–10292 |
| cancel_buy_only | 10250 | 12833 | 10166–10333 |
| cancel_buy_tail | 10166 | 12708 | 9958–10334 |
| cancel_sell_head | 10292 | 12708 | 9958–10417 |
| cancel_sell_middle | 10250 | 12792 | 10000–10291 |
| cancel_sell_only | 10250 | 12667 | 9917–10250 |
| cancel_sell_tail | 10292 | 12792 | 10209–10334 |
| deposit_cash | 10083 | 12875 | 9958–10125 |
| deposit_shares | 10125 | 12708 | 10042–10167 |
| login | 9833 | 12375 | 9792–10042 |
| logout | 10084 | 12500 | 10083–10084 |
| register | 9834 | 12625 | 9833–10042 |
| sell_duplicate_id | 9875 | 12459 | 9833–10125 |
| sell_insufficient_funds | 9834 | 12334 | 9791–10250 |
| sell_match_1 | 32208 | 36833 | 31958–32666 |
| sell_match_10 | 34042 | 36500 | 34041–34083 |
| sell_match_50 | 35667 | 39125 | 35667–35750 |
| sell_partial_resting_order | 32459 | 36125 | 32333–32541 |
| sell_partial_then_rest | 32584 | 35708 | 32125–32625 |
| sell_rest_1000_orders | 10291 | 12834 | 10000–10291 |
| sell_rest_empty | 10083 | 12542 | 9833–10125 |

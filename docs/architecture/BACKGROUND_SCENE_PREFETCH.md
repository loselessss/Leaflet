# Background scene prefetch

## Reader prefetch and cache budgets

- Rust plans nearby pages in navigation order and checks page membership without scanning the candidate list. The Qt reader retains the plan until the visible range, direction, or cache estimates change.
- Rust allows one speculative page per two available logical CPUs, up to four, while honoring the RAM budget. Each new job reserves 128 MiB. The reader samples worker memory, and Rust selects which jobs to drop when the reservation exceeds the budget.
- The Rust scene worker reads an immutable document snapshot. Results can be installed only for the matching document and revision. If the user opens a page already being prepared, the reader promotes that work to the foreground. Closing or hiding the view releases speculative work.
- Ready scenes live in RAM. Eligible evicted scenes can be compressed with LZ4 in a bounded RAM cache. The optional SQLite scratch cache stores eligible compiled packets across launches. It defaults to 1 GiB and allows SQLite to map up to 256 MiB of its file when the SQLite build supports it. The decoded packet and GPU resources have separate lifetimes and budgets.
- While idle, the reader can upload nearby scenes to the GPU one at a time. The GPU budget is based on available graphics memory and room reserved for the active page.
- Visible GPU tiles and off-screen margin tiles use separate queues. If a pan exposes uncached content, the margin job yields. At the same zoom, the renderer copies overlapping pixels and draws the new strip in one pass when it fits within the tile budget.

## Diagnostics

`ReaderPageView.prefetch_diagnostic()` reports preparation latency, prefetch hits, first paint after a page switch, cache bytes and worker cancellations. First paint can be a preview. The development function inspector reports GUI-thread timings, tile rendering, active compositor, DXGI presentation, and resident RAM per worker process. Threads in the persistent GPU scene service share one process total. See the [rendering benchmark](../benchmarks/README.md).

Set `LEAFLET_SCENE_PREFETCH=0` before launching the reader to disable speculative page preparation for a diagnostic run.

# Server-Sent Events

`AsyncHttpsSse` owns one bounded sender task and takes ownership of a Core request lease after successful `openStream()`. Stop the SSE manager before stopping Core. Do not retain the callback-scoped request/response after ownership transfer.

All client, per-client event, queued-byte, and event-size capacities are required configuration. Queue admission (`Queued`) is not proof of network delivery. Optional application ACK must be enabled explicitly; ACK validates the active stream context and sequence, and does not replace transport delivery diagnostics. Resume hints are scoped to stream/epoch; invalid or expired history requires a fresh snapshot/resynchronization according to the configured grace policy.

Admission and revocation hooks run without the manager data lock but may run in caller or sender-task context. Keep them short, thread-safe, and nonblocking. Never stop the manager from its sender task or from a hook running there.

`BasicSSE` demonstrates a one-event stream without application ACK. `ReliableSSE` demonstrates an application ACK path. `Diagnostics` contains detailed probes. These examples use one configured client slot and do not establish a supported maximum connection count.
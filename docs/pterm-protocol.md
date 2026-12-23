# PIT graphics protocol receive branches

PTERM and the door both keep game state. The same one-byte record can carry a menu key, an event selector, an arena turn, or an empty item name. The caller determines which interpretation is valid. Wire version **415** is the compatibility baseline. Version **421** groups door output into acknowledged packets and adds Latin letters from CP437 to text input. The door sends its game release number separately during registration, after any new-player fields. Use the negotiated wire version to select the transport and input behavior.

The [call-site index](pterm-call-sites.tsv) lists every direct typed frame call in the DOS 4.17 PTERM and PIT load images. Each row gives the instruction offset, enclosing routine offset, direction, diagnostic label, type, payload size, number of wire-traced calls and an example capture with the offset in that direction's byte stream. Addresses are hexadecimal offsets from the unpacked program image after the PSP. Diagnostic labels exist only in the executable. For example, PTERM uses `#MEM_10` for movement, a magic descriptor and a random effect at different sites. ASCIIZ includes the terminating zero. N in an arena block size is the actor count.

## Activation and transport

The frame rules in this table apply throughout activation, to both directions in 415 and to terminal input in 421.

| Wait | How to consume it | Reference |
| --- | --- | --- |
| Graphics invitation | The caller can stay in ANSI with Space. PTERM requests graphics with raw `05`, framed `05`, word 1 and string `P`. PIT checks the request byte and consumes the two advisory fields. | PTERM `2b1e2`, PIT `36dbc`. See [v4.18 transport](../src/pit/pterm.c) and [session](../src/pit/session.c). |
| Initial and version replies | Read the first status, then check the second for `X` before offering a version. See [protocol version negotiation](#protocol-version-negotiation). | DOS 4.17 PTERM `2b257`, `2b267`, `270f8` and [door activation](../src/pit/pterm.c). |
| Expected data frame | Scan for `18`, read the little-endian length, payload, two checksum bytes and `04`. Bytes inside the payload can have any value. ACK a validated frame with `06 06`. A typed read supplies an expected size. Strings use a variable-size read. | PTERM `2b79a`, PIT `376d1`. SyncTERM `pit_receive_record`. |
| Wrong size, checksum or trailer | The original wrong-size branch drains to `04`, sends `15 15` and charges two failures. A bad checksum or trailer costs one. Three failures exhaust the receive budget. The sender retries a rejected or timed-out frame up to three transmissions. A raw key announcement precedes the first transmission only. | PTERM `2b83a`, `2b044`, `2b3e7`. The v4.18 transport tests also exercise malformed frames and crossed keys. |
| Waiting for a key ACK | An announced host event can cross a locally sent key. Process the announcement once and resume the active prompt or exit as its selector directs. An unannounced next-turn frame is also possible during the v4.18 unarmed Fire direction wait. | SyncTERM `pit_key`, `read_input`. See the duel branches below. |

### Protocol version negotiation

The invitation and the three opening records are unchanged. After receiving them, PIT sends two separately framed one-byte statuses. All statuses below are uppercase ASCII. Each status and version word uses the normal frame checksum and requires its own transport ACK. ACK the first status before waiting for the second. ACK the second before offering a version. Wait for and ACK each response before sending another offer.

1. The first status is `Y` to continue. An uppercase `N` here ends activation immediately. Skip the second status and version exchange and follow the dismissal sequence below.
2. Only `X` (hex `58`) in the **second** status enables negotiation. Any other byte, including the legacy `Y`, selects the legacy exchange. In that case the client offers **415** once. Legacy clients ignore this status and offer 415 even when the door sends `X`.
3. After `X`, a negotiating client offers its highest supported wire version as an unsigned little-endian 16-bit word. The door answers `Y` for a supported version and `N` otherwise. On `Y`, both sides use that version for the entire session, beginning with startup and new-player signup.
4. On `N` above 415, the client offers its next lower supported version, skipping gaps. Offers must strictly decrease and include 415 as the last fallback. A repeated or increasing offer is a protocol error and PIT stops the exchange. There is no offer below 415. An `N` at the baseline ends activation. PIT also rejects a below-baseline offer with the same dismissal sequence.

When activation ends in rejection, ACK the `N`, show the failure screen and send the dismissal key with raw `05` followed by its one-byte frame. After the door's ACK, return to ANSI and preserve any bytes following the ACK for the BBS. A transport NAK (`15 15`) only requests a repeat of the same frame. It never selects a lower version.

This door accepts exactly **421** and **415**. The following examples show frame payloads after the opening records, omitting transport ACKs. The offer column shows the two payload bytes in hex. The result column shows the decimal protocol version.

| Exchange | First two statuses | Client offer and door response | Result |
| --- | --- | --- | --- |
| Legacy door | `Y`, `Y` | `9f 01` → `Y` | 415 |
| Legacy terminal | `Y`, `X` | `9f 01` → `Y` | 415 |
| Both support 421 | `Y`, `X` | `a5 01` → `Y` | 421 |
| Future client offering 422, 421, 415 | `Y`, `X` | `a6 01` → `N`, `a5 01` → `Y` | 421 |
| Client offering only 422 and 415 | `Y`, `X` | `a6 01` → `N`, `9f 01` → `Y` | 415 |

DOS PTERM 4.15, 4.16 and 4.17 all read and discard the second status and send 415. Their first and final status checks reject only uppercase `N`. The 4.17 door loads literal `Y` bytes at `36e2b` and `36e3b`.

### Door output in 421

Switch after the terminal ACKs the final `Y` accepting 421. If that ACK is lost, the door repeats the legacy `Y` frame (`18 01 00 59 56 1e 04`). Recognize and ACK it again while waiting for the first packet. Starting with the first startup record, use the same packet format on TCP, Telnet, serial and stdio. Only the door sends packets. The terminal still sends raw editor input and announced, individually framed keys. The door still replies to those frames with `06 06` or `15 15` independently of the packet sequence.

PIT accumulates output until it needs input (including a poll), starts a timed wait, waits on another node or returns to ANSI. Send nothing for an empty buffer. Send all pending entries in order in one packet and await its ACK before proceeding. A terminal must accept a packet boundary between any two logical records. There is no packet size or record count limit on the wire. The door starts with 16 KiB of storage and grows it as needed. An implementation that runs out of storage must end the exchange without applying a partial packet.

All multibyte values are little-endian. The byte strings in the tables and examples are hexadecimal.

| Field | Encoding |
| --- | --- |
| Start | `18` |
| Sequence | One byte, initially `00`, alternating with `01` |
| Entries | One or more repetitions of a 16-bit length and that many data bytes. Bit 15 marks raw bytes. Bits 0–14 give the byte count, at most 512 per entry. |
| Checksum | Four-byte CRC-32/ISO-HDLC over the unescaped sequence, length words (including bit 15) and data in order. Use reflected polynomial `edb88320`, initial value and final XOR `ffffffff`, as in zlib CRC-32. |
| End | `04` |

Escape everything between the delimiters, including the checksum. Replace `04`, `10` and `18` with `10 24`, `10 30` and `10 38` respectively. An unescaped `18` always begins a new packet, discarding any partial packet. On an invalid escape discard through the next delimiter. A receiver waiting for a packet should time out on lack of progress, allowing a large packet to take longer than ten seconds on a slow line.

Validate the entire packet, including sequence, CRC and entry boundaries, before delivering any data. Queue each ordinary entry as one typed record, preserving zero-length records and ASCIIZ terminators. Deliver raw entries in order as the corresponding unframed bytes, including ENQ, operator input and ANSI music. For example, an announced event consists of raw `05`, a one-byte record containing `06`, then a one-byte selector record and any event data. The logical reads below still apply. There are no inner frame markers, checksums or replies. A valid packet with an unexpected game record is a game protocol error. Replaying the packet cannot correct that error.

| Sequence | ACK | NAK |
| --- | --- | --- |
| `00` | `06 06` | `15 15` |
| `01` | `16 16` | `19 19` |

* The terminal initially expects `00`. On a valid expected packet, queue the entries once, ACK immediately and toggle the expected sequence. Do this before rendering, playing music or waiting for user input. On a valid repeat of the last accepted packet, ACK its sequence again without queuing anything or toggling. Keep servicing repeats while waiting for a key or key ACK. On a malformed packet, NAK the **expected** sequence and leave the queue unchanged.
* PIT keeps one packet outstanding. Only a matching ACK advances the sequence and releases the buffer. Ignore stale replies. On a matching NAK or ten seconds without a matching reply after transmission, resend the identical packet, including the start byte. Stop after three transmissions or on a failed write. On a serial port allow the transmit queue to drain when calculating the deadline. There is no send window in 421.
* Send the packet reply before any input prompted by that packet. If a terminal key crosses a door announcement, service the packet first. A timeout announcement supplies the fallback key and cancels the crossing key. If a framed key still needs delivery after an interrupted exchange, resend it with its ENQ after the packet ACK. The terminal must not count a packet retry as another key or event. After the final packet, leave the following ANSI output for the BBS.

Example packets, including escaping and CRC, start with sequence zero. The first carries the three data bytes `04 10 18`. The second releases the alias wait with event `0f` and supplies the duplicate-name result word zero.

```text
PIT    18 00 03 00 10 24 10 30 10 38 a8 f9 c5 a8 04
PTERM  06 06
PIT    18 01 01 80 05 01 00 06 01 00 0f 02 00 00 00 c1 b4 31 27 04
PTERM  16 16
```

### Text entry in 421

Both versions accept printable ASCII (`20`–`7e` hex). Starting at signup, 421 also accepts these 34 CP437 letters in raw and framed text input.

| CP437 bytes (hex) | Additional letters |
| --- | --- |
| `80–9a` | ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ |
| `a0–a5` | áíóúñÑ |
| `e1` | ß |

Use the same list for aliases, attack and loss phrases, taunts, pages, multiplayer messages and operator chat. Send one CP437 byte per character even on a UTF-8 BBS connection. For example, `Café` is `43 61 66 82`. Skip unsupported characters on both ends so the local echo and the door agree. This excludes DEL, Greek letters, drawing characters and other extended bytes outside the table. Existing strings and binary records retain their original bytes.

Numeric fields still accept only ASCII digits. Field widths and backspace count single bytes. Control keys, menu commands and game record layouts retain their 415 meanings.

### Activation and the 415 send window on reliable streams

On TCP connections, SyncTERM sends the three activation records (request, advisory word and string) before waiting for their ACKs. It still waits for both status records before sending the version. Gameplay keys remain synchronous because an announced event can interrupt a key exchange.

OpenDoors enables `TCP_NODELAY` on TCP sockets for the entire session, including the ANSI invitation and PTERM activation. It batches ANSI drawing operations and flushes prompts before waiting for input. Binary PTERM records go directly through `od_send()`.

After activation with 415, PIT sends successive records on OpenDoors stream sockets, including raw TCP and Telnet, without waiting for every reply. The window depends only on the socket type, even if `TCP_NODELAY` is unavailable. Each frame retains its own length, checksum and ACK pair. The door waits for the oldest ACK when the next frame would exceed 32 outstanding records or 1,021 framed bytes. DOS PTERM 4.17's UART receive ring wraps at 1,024 bytes (interrupt at `05703`, reader at `05e8b`). One slot distinguishes full from empty and two bytes allow for the ACK of a caller key.

PIT collects all outstanding replies before reading a key, announcing an event or returning to ANSI. A NAK for the last outstanding record permits up to two retransmissions. An earlier NAK ends the exchange because PTERM can accept a later record in the rejected record's place. A timeout also ends a windowed exchange. Serial, stdio and unrecognized transports retain the original stop-and-wait and retry behavior.

## Input, events and multiplayer

Here `05 / 06 / selector` means a raw ENQ followed by two one-byte records. In 415 each frame is acknowledged separately. In 421 the packet carries the ENQ and both records. The sequence `05 / 0f` delivers the single key 0f. The selector and key have different consumers.

| Active wait | Branch and following records |
| --- | --- |
| Ordinary menu or raw editor | At PTERM `06557`, raw ENQ announces a key. An announced key other than 06 goes to the active input handler. An ordinary serial byte goes to a raw field or chat pane. A framed menu ignores it, including ESC and the bytes of ANSI music. A mouse click sends a framed key even in a raw field. Field filters then decide which characters to keep. |
| Ordinary session events | At `06782`, 05, 06, 07 and 0c terminate with the corresponding status. 0a and 0b adjust time. 0e rings PTERM's bell and leaves the wait active. 0f toggles suspension and produces the internal result fe on release. Selectors outside the ordinary table consume no extra record. |
| Expiration during combat | After selector 06, DOS PTERM reads a direct one-byte save/forfeit decision for ordinary or resumed Arena combat. During a Dark Avenger or assassin ambush or an offline challenge, the selector ACK completes the exchange. DOS 4.17 and the current door follow this ordering. Tagged 4.18 also sends a decision during those special fights. An ordinary fight also needs the decision while its granted-mercy prompt is open, which tagged 4.18 omits. A defeat prompt needs no decision. Tagged 4.18 and pre-release builds with the fix both reported 418. For those ambiguous builds SyncTERM peeks for frame start (18 hex) and leaves the door's ANSI reset (1b hex) for the BBS terminal. |
| Operator help and status, 08 and 09 | The selector alone carries no key payload. The stock door and v4.18 explicitly bracket the operator's dialog with two announced 0f **keys**. SyncTERM handles the bracketed dismissal separately so a partial deposit survives. PTERM can apply the operator's Return to the underlying field. An unbracketed notice leaves the next ordinary key available. |
| Operator chat, 0d | The ordinary wait opens a raw two-pane chat. A second 0d closes it. A previously active editor resumes with its accumulated text and framed input. The outer multiplayer chat and challenge-result waits have their own selector tables. |
| New or edited alias | PTERM `27d2f` enters a suspended ordinary event wait. Bell, clock and termination events can occur before 0f releases it. Only then read the two-byte duplicate result at `27d39`. Both accepted and duplicate names use this sequence. |
| Outer multiplayer chat, 14 | PTERM `06c43` reads a one-byte flag, then the notice type, target word, source word and NUL-terminated name. Types E, X, W, L, H, T and * add the channel-count word. M adds message text. C, D, A, @ and S finish after the name. Flag C starts an incoming challenge. Outside this wait, 14 alone requests no notice header. |
| History skip | The DOS door can start a skip directly with a framed S, omitting ENQ. Stock PTERM can lose sync here. SyncTERM accepts that extension only in outer chat. The 4.18 sender wraps S in a normal 14 notice. A raw `18` in a nested numeric editor remains field input. |
| Challenge response, 13 | Only the result wait at `06ea2` reads one extra status byte. While awaiting a response, A starts verification, C cancels, D declines and T times out. Once accepted, or while verifying an incoming challenge, R starts the duel and T times out. Other statuses leave that wait active. Ordinary local C can cancel an outgoing request before acceptance. |
| Page check | The door and terminal explicitly call the page check at agreed menu boundaries. Its direct pending flag determines whether to read page details and display a dismissal. A page check and a chat event can occur in the same session. They have distinct framing. |

The v4.18 implementations are in [operator and editor input](../src/pit/session.c), [key transport](../src/pit/pterm.c) and [multiplayer chat, paging and challenges](../src/pit/multi.c). The corresponding SyncTERM routines are `announced_key`, `remote_key`, `alias_rejected`, `pit_message_event` and `wait_challenge`.

## Arena, inventory and shops

| Active wait | What determines the next read |
| --- | --- |
| Duel setup and turn | The first slot receives positions. The second waits for readiness and a validity byte. Zero returns it to chat, one precedes its snapshot. At the normal turn boundary, zero selects the peer turn and one selects local input. Peer readiness 0f belongs to the peer wait. The action and result determine subsequent movement, damage, modifier and loot records. |
| Fire without a ranged weapon | DOS 4.17 can still take a direction. Since 4.19, `live_weapon` requests a direction before checking the weapon. A timed-out direction can arrive as an announced C. The 4.18 release can instead supply an immediate turn. SyncTERM accepts a local direction, cancellation or a direct turn, including a turn crossing the direction ACK. Keep that turn for the turn loop exactly once. No attack payload follows the unarmed v4.18 direction. |
| Use an arena item | The six ownership words determine which slot names arrive and their order. Empty categories can immediately advance the turn. After a valid slot choice, read the 102-byte descriptor, then only the records required by its effect. An aimed item invites a direction. A kill can enter loot before the action finishes. |
| Immortal promotion during single-line combat | After rewards and loot, a turn byte of `01` starts promotion even with opponents still alive. The current door sends the reset melee, ranged, and armor records (43, 48, and 32 bytes). Scenes 91 and 92 each take one framed dismissal key before the door returns to ANSI. Registered DOS 4.15 and the DOS 4.17 demo also send a two-byte count and 48 bytes per existing Immortals row before the equipment when `IMMORTAL.DAT` exists. SyncTERM accepts both sequences. DOS PTERM 4.17 expects equipment immediately and rejects the count. |
| Stale ownership after a v4.15 Opal shot | The reported session lost the amulet on the door side. At the next visit to its empty category the first response was a turn. SyncTERM accepts a first one-byte 01 as a turn. A single 00 also encodes a legitimate blank item name, so SyncTERM takes it as a turn only when all expected slots previously had nonempty names. It clears that category and delivers the pending turn once. |
| Sell or Identify | Count the selected category's bits. With zero bits, display the empty-category notice, accept one framed dismissal key and return to the shop. With owned bits, read one name per set bit in ascending order and use its original slot letter. A valid sale then reads a name and price. Identification reads a descriptor. PTERM dispatcher `19e40`, counter `19dc3`, notice `1a2a9`, name read `1aae7`. |
| Catalog, equipment and loot | A buy catalog sends a count and rows. An owned-slot list has neither a count nor a terminator. Equipment offers, selection, cash and inventory flags determine the remaining exchange. Loot has its own item ID and descriptor. The selected magic item's dissolve flag is at offset 1d. The 4.20 door retains its selected descriptor across damage and loot. |

See [arena and duel actions](../src/pit/arena.c), [magic selection and trade](../src/pit/magic.c) and [combat](../src/pit/combat.c). The v4.18 shop also has an explicit data-error exit. If a custom owned item has a negative price, Sell or Identify can end the graphics session before the expected offer is sent (`trade_owned_item`, except for selling the configured healer item). The 96 prices in the shipped DEFAULT.PIT range from zero to 9,999,999. The DOS programs perform signed arithmetic on that field. This custom-data case was identified by source inspection.

A two-opponent promotion test started the player at 49,163,999 points. The first kill awarded 1,001 points. With an existing Immortals list, the current door completed both scenes with DOS PTERM 4.17, recorded 49,165,000 points, and reset the player to level 1. SyncTERM replays that exchange as `st_pit_pit418-arena-kill-promotion`. Against registered 4.15, SyncTERM completed the same fight with an existing list. DOS PTERM completed it with no prior list, but a rejected count on an existing list left the player at level 501 and the table unchanged. In the DOS 4.17 demo, a Crown of Heroes roll from level 7 to 10 continued combat. A roll to level 11 triggered the same promotion exchange and the same existing-list failure in DOS PTERM.

A partially stale category on an old door remains ambiguous. If it sends fewer names than the client expects, the protocol supplies no slot ID or end marker from which to reconstruct the missing bits.

## Other conditional record groups

| Group | Discriminator and example |
| --- | --- |
| Registration and returning player | Registration, saved profile state, fast login, resurrection and ambush select different sequences before the village. The 4.20 full-registration strings are `In Memoriam`, `J. Berry` and `Doug Rhea`. [Session](../src/pit/session.c) |
| Single-line arena | The actor count governs the packed positions and status vectors. Resume adds saved arena state. Enemy equipment, existing modifiers, hit/miss, survival, and rewards select the following reads. See typed calls at `0ddfc`, `0dfcc`, `2bf14` and `2c061`. [Arena](../src/pit/arena.c) |
| Battle log | Each attempted row supplies open/read status. Successful reads supply text and color. The display consumes a lookahead attempt, including after a failed display attempt. [Log](../src/pit/log.c) |
| Rankings and offline challenges | Rank and target state govern profile, challenge, payoff and loot branches. A victorious challenger enters a raw comment before the refreshed ranking. [Rankings](../src/pit/rankings.c) |
| Tavern and casino | Tavern outcomes select fields for the particular encounter. Casino rules select the card arrays, dice or reel records. For example, blackjack sends the two five-card arrays at deal time and resolves the remainder of the hand locally. [Tavern](../src/pit/tavern.c) and [gambling](../src/pit/gambling.c) |

## Verification and limits

The DOS 4.15, 4.16 and 4.17 terminals all completed Fast Login and returned to the BBS using 415 after receiving `Y`, `X` from the updated door. The [transport tests](../tests/pterm.c) cover version fallback, input filtering, both example packets, retries and buffer growth past 64 KiB. The [socket tests](../tests/playtime.py) exercise both accepted versions on TCP and Telnet, including a simulated 421 terminal that rejects the startup packet once, signs up and exits. They also check a rejected offer followed by 415.

The reference images were DOS 4.17 PTERM.EXE (SHA-256 `223c490159ad04e3949be8ab44e0d3b1c26b07df4d0f51f725e81c1fc3970c63`) and PIT.EXE (`b32b335db46acde8a1b2f9934b2f2c8a4102d874b1edee8bfacc4e5ed6aaca43`). The reference corpus tools `audit_call_references.py` and `check_call_coverage.py` matched the disassembly to independently checksummed directional frames. The index covers 309 client sites and 336 door sites. Of the 301 client receive sites, 295 have a wire observation. The remaining six reads and two sends occur in helpers with no identified direct caller. The paired logs exercise all 336 original door sites. These are site counts. A single site can serve multiple game branches.

The separate SyncTERM replay sweep used 483 historical captures, including original paired sessions, independent client probes, injected transport failures and recordings ending at an input prompt. Replay with `--allow-eof` checks the available prefix. A timeout test also needs timed input. Of those captures, 446 matched the recorded prefix, up from 445 before the input changes. The additional match was `transport-pterm-boundaries`, which includes activation rejection. Every previous match still passed.

| Captures that differed | What the comparison covers |
| --- | --- |
| 8 activation and BBS handoff controls | Alternate caller requests, version numbers or ANSI choices differ from the bytes a normal SyncTERM graphics client sends. |
| 12 transport controls | Six `transport-door-*` recordings, `transport-retry`, and five `transport-pterm-*` fault and timeout recordings. Use the transport tests to compare retry budgets and deadlines. |
| 10 historical branch and failure recordings | Three `arena-idle-*` recordings, `arena-level-cutoff-native-terminate-existing`, `shop-ranged`, `multiline-chat-history-pterm`, both stock node-1 category/item timeout recordings, `slow-login-missing-table` and `first-login`. Some record a failure in the original pair. |
| 7 other byte differences | `arena-attack`, `arena-magic-effects`, `arena-pack` and `arena-resume` differ at an ACK near the end. `multiline-node1` differs during startup. `mouse-multiline-node1` includes mouse input in a raw editor. `raw-amount-probe` deliberately sends raw bytes after sysop chat. |

The checked-in SyncTERM suite adds complete exchanges for inactive selectors, interleaved alias events, status rejection and dismissal, empty shops, and unarmed Fire.

For v4.18, the native transport regression covers raw and framed input followed by an unread sentinel. Local BBS socket sessions exercised registration and alias retry, returning-player login, village purchases and bank, empty Sell and Identify, arena and loot, chat, paging, live and offline duels, promotion, tavern, all five casino games, and ANSI handoff. A live two-node unarmed Fire accepted a manually entered east direction. A separate deterministic offline duel made a lethal eastbound Opal shot with the Healing Elixir in inventory, took another item, exited normally and checked the saved ownership bits for both original items. This last check covers one ordering of shot, kill and loot. The 25 socket transcripts included 21 standard graphics conversations which replayed through handoff, two deliberate version rejections and two ANSI selections. The local standard-I/O launch was also exercised. The socket probe used the current full-registration strings and the standard PTERM advisory fields.

Run the door tests with `ctest --test-dir build --output-on-failure` in the configured build tree's parent. In the SyncTERM checkout, run `ctest --test-dir build --output-on-failure -R '^(st_pit_|syncterm_pit($|_))'`. Useful original capture names include `transport-pterm-boundaries`, `new-player-probe-duplicate`, `raw-amount-clock-chat`, `multiline-chat-history-pterm`, `multiline-challenge-control-node1`, `multiline-timeout-fire-node1` and `magic-shop-probe-stock`.

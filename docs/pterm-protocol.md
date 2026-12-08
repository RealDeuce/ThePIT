# PIT graphics protocol receive branches

PTERM and the door both keep game state. The same one-byte frame can carry a menu key, an event selector, an arena turn, or an empty item name. The caller determines which interpretation is valid. The graphics protocol uses wire version **415**, including in releases 4.17 and 4.18.

The [call-site index](pterm-call-sites.tsv) lists every direct typed frame call in the DOS 4.17 PTERM and PIT load images. Each row gives the instruction offset, enclosing routine offset, direction, diagnostic label, type, payload size, number of wire-traced calls and an example capture with the offset in that direction's byte stream. Addresses are hexadecimal offsets from the unpacked program image after the PSP. Diagnostic labels exist only in the executable. For example, PTERM uses `#MEM_10` for movement, a magic descriptor and a random effect at different sites. ASCIIZ includes the terminating zero. N in an arena block size is the actor count.

## Activation and transport

| Wait | How to consume it | Reference |
| --- | --- | --- |
| Graphics invitation | The caller can stay in ANSI with Space. PTERM requests graphics with raw `05`, framed `05`, word 1 and string `P`. PIT checks the request byte and consumes the two advisory fields. | PTERM `2b1e2`, PIT `36dbc`. See [v4.18 transport](../src/pit/pterm.c) and [session](../src/pit/session.c). |
| Initial and version replies | Receive the first status. Uppercase N opens the failure screen. Otherwise read and discard the second status, send word 415, then read a final status. Again only uppercase N rejects. On rejection, wait for a framed dismissal key and its ACK before handing pending text back to ANSI. The registration release number arrives separately. | PTERM `2b257`, `2b267`, `270f8`. SyncTERM `pit_activate` and login. |
| Expected data frame | Scan for `18`, read the little-endian length, payload, two checksum bytes and `04`. Bytes inside the payload can have any value. ACK a validated frame with `06 06`. A typed read supplies an expected size. Strings use a variable-size read. | PTERM `2b79a`, PIT `376d1`. SyncTERM `pit_receive_record`. |
| Wrong size, checksum or trailer | The original wrong-size branch drains to `04`, sends `15 15` and charges two failures. A bad checksum or trailer costs one. Three failures exhaust the receive budget. The sender retries a rejected or timed-out frame up to three transmissions. A raw key announcement precedes the first transmission only. | PTERM `2b83a`, `2b044`, `2b3e7`. The v4.18 transport tests also exercise malformed frames and crossed keys. |
| Waiting for a key ACK | An announced host event can cross a locally sent key. Process the announcement once and resume the active prompt or exit as its selector directs. An unannounced next-turn frame is also possible during the v4.18 unarmed Fire direction wait. | SyncTERM `pit_key`, `read_input`. See the duel branches below. |

## Input, events and multiplayer

Here `05 / 06 / selector` means a raw ENQ followed by two separately acknowledged one-byte frames. In contrast, `05 / 0f` delivers the single key 0f. The selector and key have different consumers.

| Active wait | Branch and following records |
| --- | --- |
| Ordinary menu or raw editor | At PTERM `06557`, raw ENQ announces a key. An announced key other than 06 goes to the active input handler. An ordinary serial byte goes to a raw field or chat pane. A framed menu ignores it, including ESC and the bytes of ANSI music. A mouse click sends a framed key even in a raw field. Field filters then decide which characters to keep. |
| Ordinary session events | At `06782`, 05, 06, 07 and 0c terminate with the corresponding status. 0a and 0b adjust time. 0e rings PTERM's bell and leaves the wait active. 0f toggles suspension and produces the internal result fe on release. Selectors outside the ordinary table consume no extra record. |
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
| Fire without a ranged weapon | DOS 4.17 can still take a direction. Current v4.18 `live_weapon` requests a direction before checking the weapon. A timed-out direction can arrive as an announced C. Earlier 4.18 traffic can instead supply an immediate turn. SyncTERM accepts a local direction, cancellation or a direct turn, including a turn crossing the direction ACK. Keep that turn for the turn loop exactly once. No attack payload follows the unarmed v4.18 direction. |
| Use an arena item | The six ownership words determine which slot names arrive and their order. Empty categories can immediately advance the turn. After a valid slot choice, read the 102-byte descriptor, then only the records required by its effect. An aimed item invites a direction. A kill can enter loot before the action finishes. |
| Stale ownership after a v4.15 Opal shot | The reported session lost the amulet on the door side. At the next visit to its empty category the first response was a turn. SyncTERM accepts a first one-byte 01 as a turn. A single 00 also encodes a legitimate blank item name, so SyncTERM takes it as a turn only when all expected slots previously had nonempty names. It clears that category and delivers the pending turn once. |
| Sell or Identify | Count the selected category's bits. With zero bits, display the empty-category notice, accept one framed dismissal key and return to the shop. With owned bits, read one name per set bit in ascending order and use its original slot letter. A valid sale then reads a name and price. Identification reads a descriptor. PTERM dispatcher `19e40`, counter `19dc3`, notice `1a2a9`, name read `1aae7`. |
| Catalog, equipment and loot | A buy catalog sends a count and rows. An owned-slot list has neither a count nor a terminator. Equipment offers, selection, cash and inventory flags determine the remaining exchange. Loot has its own item ID and descriptor. The selected magic item's dissolve flag is at offset 1d. Current v4.18 retains its selected descriptor across damage and loot. |

See [arena and duel actions](../src/pit/arena.c), [magic selection and trade](../src/pit/magic.c) and [combat](../src/pit/combat.c). The v4.18 shop also has an explicit data-error exit. If a custom owned item has a negative price, Sell or Identify can end the graphics session before the expected offer is sent (`trade_owned_item`, except for selling the configured healer item). The 96 prices in the shipped DEFAULT.PIT range from zero to 9,999,999. The DOS programs perform signed arithmetic on that field. This custom-data case was identified by source inspection.

A partially stale category on an old door remains ambiguous. If it sends fewer names than the client expects, the protocol supplies no slot ID or end marker from which to reconstruct the missing bits.

## Other conditional record groups

| Group | Discriminator and example |
| --- | --- |
| Registration and returning player | Registration, saved profile state, fast login, resurrection and ambush select different sequences before the village. The 4.18 full-registration strings are `In Memoriam`, `J. Berry` and `Doug Rhea`. [Session](../src/pit/session.c) |
| Single-line arena | The actor count governs the packed positions and status vectors. Resume adds saved arena state. Enemy equipment, existing modifiers, hit/miss, survival, and rewards select the following reads. See typed calls at `0ddfc`, `0dfcc`, `2bf14` and `2c061`. [Arena](../src/pit/arena.c) |
| Battle log | Each attempted row supplies open/read status. Successful reads supply text and color. The display consumes a lookahead attempt, including after a failed display attempt. [Log](../src/pit/log.c) |
| Rankings and offline challenges | Rank and target state govern profile, challenge, payoff and loot branches. A victorious challenger enters a raw comment before the refreshed ranking. [Rankings](../src/pit/rankings.c) |
| Tavern and casino | Tavern outcomes select fields for the particular encounter. Casino rules select the card arrays, dice or reel records. For example, blackjack sends the two five-card arrays at deal time and resolves the remainder of the hand locally. [Tavern](../src/pit/tavern.c) and [gambling](../src/pit/gambling.c) |

## Verification and limits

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

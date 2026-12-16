# Networked walkers

The walker apps (136, 137, 143) can host or join a session through the relay
(`docs/relay.md`). Every player sees the other players' walkers walk, jump
and fall. Headless bots can fill a session.

## Running it

```sh
# a relay (prints "relay listening on port P")
bin/rae run tools/relay/Main.rae -- --port 7777
# a window that hosts (prints "[net] invite T": the relay token and the
# session key, lib/net/relay RelayWire)
RAE_WALKER_NET=host RAE_WALKER_RELAY=127.0.0.1:7777 bin/rae run examples/143_walker_forest/Main.rae
# more windows that join
RAE_WALKER_NET=join RAE_WALKER_RELAY=127.0.0.1:7777 RAE_WALKER_TOKEN=T bin/rae run examples/143_walker_forest/Main.rae
# headless bots (tools/walkerBot)
bin/rae run tools/walkerBot/Main.rae -- bot --relay-port 7777 --token T --seed 3 --seconds 60
```

`RAE_WALKER_NET_SECONDS=n` makes a window leave the session and close n
seconds after it joined. With no `RAE_WALKER_NET` an app is offline, as before. An app can also set
`WalkerAppSettings.net` itself.

## The pieces

- `lib/app3d/walkerNetSystem/WalkerNetSystem.rae`: the session with no
  window and no physics. A `WalkerPose` component (position, heading, speed,
  airborne, knocked down, clip) per walker, replicated with
  `lib/net/replication`, player slots from `lib/net/session`, over
  `lib/net/relay/RelayConnections`. Each player moves its own walker: it
  sends its pose as its replication input, and the host sets that player's
  entity to it and replicates it to everyone. A player draws the other
  walkers from the interpolated table (`shownPoses`).
- `lib/app3d/remoteWalkerSystem/RemoteWalkerSystem.rae`: the app side. The
  local walker's pose comes from its controller and mover. Each remote
  walker that appears gets a character of its own (controller, clip, model,
  height, mover, name label "Player <n>"), and the character is freed when
  the walker leaves: its ragdoll taken apart if it lies, its rows in the
  world and the physics cleared, the entity freed. The character is driven
  with the crowd's mover drive: it walks or runs toward the remote pose,
  jumps when the remote walker takes off, and gets a knock when it falls.
  So remote walkers use this app's physics, clips and ground. A character
  more than 3 m from its remote walker is moved there at once. A window
  shows up to 32 remote walkers (the renderer has 64 skin palettes). In a
  networked session the app has no crowd: every other character is a
  player.
- `tools/walkerBot/Main.rae`: a headless host or bot. A bot walks in a
  circle round the host's walker, jumps every 3 s and falls every 15 s.
- `tools/walkerBot/migration-check.sh [BOTS] [WINDOWS]`: kills the host mid-session
  ("A host that goes").
- `tools/walkerBot/soak.sh [SECONDS] [BOTS]`: relay, headless host and bots
  joining and leaving in 20 s waves. It fails on a bot that never played, a
  desync, a leak at exit, or host memory that grew between quiet points.

## A game's own messages

A game on the kit (docs/walker-kit.md) sends its own messages through the session
(`app3d/walkerNetSystem/WalkerNetGameMessages`): `walkerNetSendToHost(net:, bytes:)`
from a player, `walkerNetSendToPlayers(net:, bytes:)` from the host, reliable and in
order; a false answer means no connection to send on yet, or (from the host) that a
player's connection refused it. A reliable message that finds its connection's send window
full waits for room and goes out in order (`lib/net/Connection` connectionSendReliable; case
`compiler/tests/cases/1768_reliable_waiting`): only past 16 windows' worth of bytes waiting is
one refused, counted in the connection's `stats.reliableRefused`; `walkerNetSendStats` sums a
side's waited and refused messages for its log. State the next message replaces (a pose
sent every frame) goes unreliable instead, `walkerNetSendToHostUnreliable` and
`walkerNetSendToPlayersUnreliable` (at most fragmentBytes): it may be lost, and one older
than the newest received is dropped, so it never fills the reliable window. A game that
sent every frame's poses reliably kept a host's window full, and before the waiting room
lost whatever it sent last in a frame without a word. `walkerNetTakeGameMessages`
gives what came, each with the sender's relay peer id at the host (-1 at a player);
`walkerNetHasPeer` says whether that player is still in the session. After a host
migration they reach the new host; what the old host held is the game's to rebuild.
Checked in `compiler/tests/cases/1342_walker_game_messages`.

## Entities owned by peers

A game where each machine simulates what is near its own player (a bot, a car) hands those
entities from machine to machine as the players move: `lib/net/Ownership` (case
`compiler/tests/cases/1552_net_ownership`). Every peer keeps an `Ownership`; the host's table
says who owns each entity and is the truth.

- **The owner simulates, the others draw.** Each frame a peer runs the entities
  `ownershipSimulates` says it runs, from their `state` (the app's numbers, with the tick they
  are of), and gives the result to `ownershipSetState`. The host takes an entity's state only
  from its owner and each tick once (`taken` lists this frame's, for the app to replicate), so
  every tick of an entity is exactly one peer's.
- **A hand-over** (`ownershipWant(netId, owner)` at the host, from the game's rule, such as
  `ownerByNearest` with a margin so two players at one distance do not take turns): the host asks
  the owner, the owner sends its state to the new owner in one message and keeps simulating, the
  new owner steps that state to its own tick, simulates from it and says it takes it, and the
  host switches the owner at once and tells every peer. The old owner stops when told. Up to
  the switch the host takes the old owner's states, from it the new owner's, so the entity
  goes on without a jump and never has no owner. To the host itself it is the same, with the
  host taking it from the offer.
- **Peers that go.** A player that leaves: `ownershipPeerLeft` at the host, which takes its
  entities from the newest state it has. A host that goes: the new host calls
  `ownershipBecomeHost(formerHost)`, which gives it the old host's entities (and any it was
  taking) and tells every peer every owner again; the others call `ownershipHostChanged`.

Over a walker session the messages are game messages: a player sends `ownerMessageBytes` of
each outbox message with `walkerNetSendToHost`, the host with `walkerNetSendToPlayers` (to every
player; a message names its peer and the others leave it), and each side reads
`walkerNetTakeGameMessages` with `ownerMessageFromBytes` (it starts with byte 77, so a game's own
messages can share the channel). Peer ids are relay peer ids: the host is 0, a player its
`relayPlayer.client.peerId`. At the host, set a message's `from` to the peer id the session
gives the message, so a player cannot speak for another. A promoted player hosts as peer 0
(`becameHost`): call `ownershipBecomeHost(formerHost: 0)`, then `ownershipRenamePeer(from:
<its old id>, to: 0)`; on `hostChanged` the others call `ownershipHostChanged(host: 0)`, and
the new host's owner messages set their tables right.

## Desync check

With every snapshot the host replicates a `WalkerNetCheck`: the sum of all
pose values it captured. A player that applied the same snapshot sums its own
copy, and a difference counts as a desync (`net.desyncs` of `net.checks`).

## Walkers that touch

Each client owns one walker and draws every other one as a copy, a moment in the past.
Treating such a pair like two local characters never comes to rest: on one spot both
clients pushed their own walker the same way, and then each drew the other just behind
it, so each was pushed on by the copy, without end. Two idle 143 windows went 57 m in 35
s at a steady 1.64 m/s. So a bump with a copy (`resolveRemoteContact`,
app3d/CharacterContactRules) works differently:

- A copy is never moved by a bump, and two copies do not bump. Each is where its own
  client says.
- At rest, only one side gets out of an overlap: the lower net id
  (`walkerLocalYields`), which every client agrees on. It slides out and does not walk.
- A walker is shoved only by a walker that says it is moving (its pose's speed) and is
  really closing on it. A copy catching up, or trailing behind when both go the same
  way, does not shove.
- A walker on the move presses into a copy to 60% of their two radii, enough to reach
  the real walker and shove it, then slides round it.
- A bump only knocks over this client's own walker. The others see it fall from its pose.

So a session needs no spacing at its spawn. Measured on 2026-11-04, standing idle through
a relay: two 143 windows ended 0.6 m apart, and four within 2 m in a line, all at speed 0,
with 0 desyncs. Case 1343 runs this with real movers and no window: 2 and 3 walkers on one
spot, a walk-in with either net id walking, and a runner.

A hit through a copy is judged by the fastest the walker has said it went in the last 0.3
s (`heldRemoteMover`), while its copy is still at a run. A runner's own client slows it at
the first touch and its pose says so, so the other client would otherwise see 3.41 m/s at
the hit, under the 3.5 m/s it takes. So a runner into someone standing knocks them over on
their own client and stays up, and two runners head on both fall. A runner that brakes to
a walk before it arrives, a walker, and a runner brushing past knock nobody over. Checked
on 2026-11-04: a 143 window standing, and a scripted runner sending a real runner's poses
over a relay at 4.2 m/s: the window's walker fell, and the runner read that back over the
network, 0 desyncs. The fall of a copy on the runner's own client is the older path
(`pose.knockedDown`); no window was the runner in this check.

## A slow start, and a player that stalls

Nothing reaches the relay while a frame is running, so a window whose frames stop
for a while looks gone. Two things deal with that:

- **The session starts after the first frames have settled** (`walkerNetStartDue`):
  once 5 frames in a row took under 500 ms, or 60 s after the first frame on a
  machine that never gets there. This matters most for a host, which cannot come
  back: its session goes with it.
- **A player that lost the session joins it again** (`recoverPlayerSession`). A
  stall can outlast any of three clocks: the relay's peer timeout (10 s), the
  relay client's silence timeout (15 s) and the connection's (5 s). Each used to
  leave the player stuck until it quit. Now it frees what it knew of the session
  and joins again as a new player, so it may come back as "Player 3" where it was
  "Player 2". It logs `[net] lost the session (...): joining again`. A session that
  ended, or a refusal, is left alone.

Checked on 2026-11-04 on one MacBook with a relay at its default timeouts: four
143 windows started at once all joined (no timeouts, 0 desyncs), and a joined 143
window frozen with SIGSTOP for 12 s came back and played (the relay counted the
timeout, 0 desyncs). Those windows' first frames were quick, 390-683 ms to the
start of the session, so the settled start itself was not stressed on this
machine; case 1340 tests it and the recovery with short timeouts.

### A host that goes

A session outlives its host, whether the host stalled, froze, crashed or quit. The
relay promotes a player (a desktop first), and:

- **The promoted player hosts** (`walkerNetTakeOver`) from its copy of the world, as
  in docs/replication.md, "Host migration", and logs `[net] the host went: hosting
  the session now`. The invite stays the same.
- **The other players connect to it** and get a whole snapshot.
- **An old host that was only stalled comes back as a player** of the same session
  (`hostLost`), because the relay answers it `forgotten`. The new host stays.
- **A host that was alone** has no session left to go back to, since the relay closed
  it. It hosts a new one, and that means a new invite, which it logs.

The two other options were weighed and not taken. A longer relay
timeout makes every peer that is really gone take longer to notice, and a stall can
still outlast it. A thread that sends keep-alives keeps only the relay satisfied: the
connections still time out, and it cannot help a process that is frozen or dead.

**A remote walker's character stays through it.** A player keeps which entity holds
which net id across the reconnect (`replicaPlayerForNewHost`), and the new host keeps
the net ids. So only the old host's walker goes away. What a player sees with the
default timeouts: connections time out at 5 s and the relay at 10 s, so the walkers on
screen stand at their last poses until the relay promotes someone at 10 s, then move
again. One that moved more than 3 m in that time jumps to its pose. A host that quits
on purpose is replaced at once.

**The app is told.** `walkerNetEvents(net:)`, read after the frame, lists what changed
this frame, and `walkerNetIsHost` says which side this is now:

| event | meaning |
|---|---|
| `becameHost` | the relay promoted this player: it hosts, with the same invite |
| `hostChanged` | another player hosts: this side reconnects to it |
| `becamePlayer` | this side hosted, the relay lost it, and it came back as a player |
| `hostingNewSession` | this side hosted and has no session to go back to: a new invite |
| `playingAgain` | a player that reconnected has the host's word again |

A stall of 5-10 s leaves the host in place: its connections and the players' end, and
the players connect again. The host then gives them new slots, so in that case the
walkers do get new characters.

`tools/walkerBot/migration-check.sh [BOTS] [WINDOWS]` kills the host with SIGKILL,
with a relay at its default timeouts, and fails if a survivor is not back within 13 s,
if not exactly one hosts, on a desync, or if a window makes a new character for a
walker that stayed. Measured on 2026-11-04, one MacBook:

| session | back after the kill | characters made | desyncs |
|---|---|---|---|
| 3 bots | 10.0 s the new host, 10.2 s the others | not applicable | 0 |
| 2 143 windows, 2 bots | 10.0 s the new host (a window), 10.2-10.3 s the others | 0 | 0 |

A frozen host that comes back was checked once, before characters stayed through a
migration: a 143 host frozen by SIGSTOP for 12 s, with a 143 window and a bot joined.
The window hosted and the old host came back as a player. Case 1341 covers this with short
timeouts, a killed host, a second migration, a host alone, a shorter stall and a host
that quits.

## Measured (2026-11-03, one MacBook, loopback)

- `soak.sh 600 20 4`: 10 minutes, 4 143 windows joined all the time and 20
  bots per 20 s wave (580 bot sessions, at most 24 other walkers at once).
  Desync checks: 104,637 by the bots and 8,000-11,700 by each window, 0
  desyncs. Host live allocations at the first and the last steady point
  (the 4 windows, no bots) were equal: 2 strings, 761 buffers. No relay,
  host or bot process leaked at exit. (The windows then left one 2 MB
  buffer at exit, offline too: the grass picture's decoded PNG in
  lib/SurfaceImages, freed since; soak.sh now checks the windows as well.)
- Two 143 windows (one host, one joined) and 3 bots: the joined window
  shows the host's walker beside its own, bots running in, and bots lying
  where they fell.
- A window's session starts at its first frame: started before the app's
  loading, the connect attempt ran out (5 s) before the first frame, and
  the window never joined. A player whose connect attempt runs out before
  the welcome now tries again.

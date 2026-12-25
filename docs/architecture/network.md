# Network play

One host and up to 16 players. Players talk to the host alone; the host decides what happens and tells them. Messages,
text or bytes, arrive whole and in order, or the connection ends. A host takes up to 64 KiB from a player in one message
unless `net.host({max_message_kb})` says more (4096 at most); it sends up to 4 MiB.

## Parts

- `engine/net`: the table (`aether/net/session.h`) and what carries it. No engine types, so it is tested and fuzzed
  alone. `tcp_carrier()` is what an engine has; `memory_carrier()` joins two engines in one process, for tests.
- `aether/net/link.h`: the protocol of one connection, without the socket. `aether/net/noise.h`: its encryption.
- `commands_net.cpp`: `net.host`, `net.join`, `net.leave`, `net.send`, `net.peers`, `net.drop`, `net.code`, `net.new_code`, for scripts and tools.
- A game asks for the network in its project: `network.json` `{"enabled": true, "port": 47800}`. Without it, `net.host` and
  `net.join` are refused.

## Ports and listening

**Nothing listens unless `net.host` is called**, by a script or a tool, in a project whose `network.json` allows it. A
table listens at TCP port **47800** unless `network.json` says another, and `net.join` uses the same when the address
names none. It listens at 127.0.0.1 and ::1 only, and only these (and `localhost`) can be joined, unless the game and
whoever runs it both ask for more ([Opening to other machines](#opening-to-other-machines)).

An exported game can host too, so its program asks the system for a listening socket, which it did not before. The check
`player_program_takes_no_commands` holds it to that one: it has neither the command server nor its listener.

## The room code

The only secret. `net.host` makes it (libsodium's random numbers): 16 characters of 32, without 0, O, 1 and I, so **80
bits**, shown as `XXXX-XXXX-XXXX-XXXX`. A game cannot set one of its own. `net.code()` gives it to the host's script in
`ui()` alone, and to a tool; a player passes it on, and `net.join` takes it in either case, with or without dashes. It is
not in `sim.recording`, the log, `script.status`, `net.peers`, a saved game or an error. A script whose `ui()` wrote it
into its `state` would put it into saves all the same, and so would a player's script that keeps the typed code there;
nothing stops that but the script.

`net.new_code` (`net.newCode()`) gives the open table a new code. The old one ends at once, also for who is on the way in
with it; who has a seat stays. With `net.drop` this is how somebody is kept out for good.

## The protocol

On the wire every message has its length before it, two bytes. First the handshake of
**Noise_XNpsk0_25519_ChaChaPoly_SHA256** ([Noise, revision 34](https://noiseprotocol.org/noise.html)) on libsodium's
primitives: 48 bytes from the player, 80 from the host (with the table's id, hashed), 64 from the player again (their key,
sealed). The prologue is `aether table` and the protocol's version, the pre-shared key SHA-256 of the room code. No more
round trips than without the third message: the hello goes with it. Everything after it is in Noise's transport messages, of up to 65535 bytes.

Inside them a frame is 4 bytes of length (least first), one byte of kind and the body. A player says hello (its name); the
host answers welcome (the player's number, its name) or refuse. Then text (UTF-8), bytes, bye (why) and ping.

- A first message that is not the handshake of one who has the code gets **no answer**, and the connection is closed
  1 s after the message, whatever was wrong: another code, another version, or not this protocol at all. The host makes
  its key pair only for a first message that passed.
- A Noise message is full (65519 bytes of the frame) or ends its frame. One that does neither, or is empty, ends the
  connection, so that nobody makes the host work on messages that carry next to nothing.
- A frame longer than 1 KiB before the welcome, or than the table takes after it, ends the connection as soon as its
  length is read.
- Anything out of turn or malformed ends the connection. A player at the table is told why.
- A name is 1 to 64 bytes of UTF-8 without control characters, characters that take no room, or characters that turn the
  direction of writing. **A name proves nothing**: two players may give the same, or the host's. Who somebody is, the
  host learns from their key (below).
- A ping when nothing was said for 5 s; 15 s without a byte and the other side is gone.
- One who does not take what is sent, so that more than 16 MiB wait for them, is dropped.

## Who a player is

The host's `on_net` gets `who` with `join` and `back`: 32 hex characters, a hash of the public key that the player proved
to hold in the handshake. Keep seats, roles and notes under `who`, never under the name. Others at the table get neither
unless the game sends it.

- **One secret per player, one key per table.** The player's engine keeps 32 random bytes; the key shown at a table is
  made from them and the table's id (HMAC-SHA-256). Two tables cannot tell that they see the same person.
- **The table's id** is made by the first `net.host` and comes with the `hosting` event. The game keeps it in the state
  that its saved games hold and gives it to `net.host({table})` from then on. **Without it everybody is new** each time.
- **The file** is `player.key` in the user's application data (`aether.player`), made at the first join, readable by that
  user alone (mode 0600; on Windows an access list with that user only: **not tried, no Windows machine yet**). It is not
  encrypted, like an SSH key without a passphrase, and never in a project, a saved game, a record or a log. A damaged one
  is reported and left as it is. `aether run --identity FILE` takes another: needed for two guests on one computer.
  An exported game has no such switch: two copies of it as guests on one computer take the seat from each other.
- **Changing computers, or a new installation:** before the first join on the new one, copy `player.key` there. It is in
  `~/Library/Application Support/aether.player/` on macOS and `%LOCALAPPDATA%\aether.player\` on Windows; make the folder
  if it is not there, and keep the file from other people. A join with no file there makes a new one, which the copy then
  replaces. With the file the player has their `who` at every table as before. There is no export command.
- **`player.key` lost, and no copy of it:** there is no account and no recovery. The next join makes a new key, so at
  every table the player is somebody new. They tell the host who they are; the game, if it has a way, moves the seat
  to the new `who` and forgets the old one.
- **A stolen file and the room code** let somebody sit as that player. `net.new_code`, and the game forgetting that `who`,
  end it.
- **The same key again** while its connection is still held (a line that dropped, a second window): the newer one has the
  seat, with the same number; the older is told "this seat was taken over by another connection of yours" and the engine
  does not connect again by itself. The host's game hears `back`, not `leave` and `join`. A full table lets its own back in.
- A host that names another table's id gets the key the player has there, but cannot use it elsewhere: what is proved is
  bound to that one handshake. It could tell that this is a player whose `who` at that table it already had.

## Those who come and those who send too much

The addresses below are an IPv4 address or the /64 of an IPv6 one. A household, or everybody behind one relay, is one
address, and so is everybody on 127.0.0.1.

- **Failures** are counted for each address alone: from 5 within 60 s on, one new connection of that address a second; at
  20, none of it for 60 s. There is no lock for the whole table: the code's 80 bits do the rest. Who is at the table is not
  touched, and a connection that sends no whole first message is not a guess.
- **Without a seat**, 64 connections that have not shown the code are kept, 16 of one address. When there are too many,
  the oldest of the address that holds the most goes. 16 that have shown it, 4 of one address, are counted apart, so that
  one that has not never pushes out one that has. One that is not at the table within 5 s is closed.
- Of one address, 60 take a seat within a minute; the next is told to wait. When the table closes, it stops listening
  before it says goodbye. A player who hangs up gives the seat back at once, also while the host has not taken in what they
  sent; what had not been read is lost, and what waited for the game gives way if a newcomer would be kept out by it.
- A player closed before the host can have looked at its code (sooner than 1 s) tries again within its 5 s.
- **Frames**: one player may send 1000 at once and 200 a second after that, and all of one address four times as much. The
  allowance belongs to the address and the name, not to the connection, so joining again brings no new one. A household
  with more than four seated players gets the rate and the burst of one player for each. A new name at an address
  where somebody sits starts with 100 frames and not 1000. An address has an allowance only once it has
  shown the code, and no more than 2048 are kept.
- **Turns**: what has arrived waits in a queue for each player, taken in turns. A player whose queue holds 256 events or
  4 MiB is not read from, and TCP makes them wait; the others are. While 4096 events or 64 MiB of all wait, nobody new
  takes a seat.
- **Scripts**: the `on_net` calls for one player's messages, and the `on_message` calls for what they sent on, may do 1000
  steps of work in a tick, those of all players 5000. What is over waits for the next tick, in the player's own queue.
  The game's own messages between scripts are delivered first and have their own limits (1000 a tick, their own steps),
  so that what players cause cannot make them get lost.
  A player one of whose messages took a whole share (1000 steps) is heard after the others for the next 120 ticks, so that
  mixing in cheap ones or leaving does not bring them to the front again. One of their messages is heard in a tick even
  when the others have used it up. Somebody who joins gets a new number, which starts among the quiet: who leaves and joins
  again and again still delays them, as often as joining is allowed (60 times a minute from one address).
- **C++**: a game's `on_net` is handed the same events from the same queues, so what waits for the scripts waits for it
  too, with or without a script in the game. No step counts in C++: what `on_net` takes for a player's message is timed
  (processor time of the game's thread, not of work handed to workers), and what is over the message's price becomes that
  player's debt. What the game does with a message later, in `on_tick`, counts against nobody. A player with four pieces of `later()`
  work out, started by their messages or by those pieces' `done`, is not heard until one lands.

**A table that the crash guard opens again** keeps its code, its id and its numbering, so who joins again has the same
`who` and a number nobody had before. What it counts against an address (wrong codes, a lock, the joins of the last minute) goes with
it, and for 60 s nobody starts with a burst.

**Before a table opens to the internet**, one thing is still missing: a limit of seats per address (whoever has the code
can sit on every seat, with a key made for each).

## A script that fails at a table

While a table is open, host or guest, a call of a script that fails (an exception, its memory, its steps or time) is
**skipped and the script stays on**: in `update`, `ui` or anywhere. Another player must not be able to switch a game off.
`script.status` (`last_error`, `resting`) and the log name it, the log once a second at most.

- The third call in a row that ran out of steps or time, and the sixtieth in a row that threw, **rests for 1 s** and is then
  tried again. The script's other calls run meanwhile.
- A failure on what a player sent rests nothing and counts towards neither: it costs that player's share of the tick. The
  script hears of it in `on_net` as `{type: "error", peer, reason}` and may `net.drop` them.
  One call can still hold the game for a quarter of a second before the clock ends it: run no regular expression with
  nested repeats, such as `(a+)+`, on what a player sent, and put out who keeps causing errors.
- **`this.state` may be half changed** by a call that failed. Check what was received first, then change.
- When the table closes, the rule of every other time holds again from the next failure on: the script is switched off.

## What it protects against, and what it does not

Who is meant: someone who can reach the host's port, or who reads and changes what passes between host and player. Today
that means another program or user of the same machine; the same list is meant to hold on a network.

**Protected**

- *Getting in without the code.* A player proves it has the code with its first message; the host says nothing to others.
- *Guessing the code over the connection.* At most about 30 tries a minute (20, and the 8 that may be open when it locks).
  2^79 tries, half of the codes, take about 3 x 10^16 years at that rate.
- *Guessing the code from a recording of the traffic.* The first message lets a listener check a guess at home, with one
  chain of SHA-256 for each. At 10^10 guesses a second (an estimate of a large rig), half of the codes take about
  2 million years. There is no password stretching: the code is random and long enough, and only the engine makes it.
- *Reading, changing, repeating or leaving out messages* after the handshake: each is encrypted and authenticated with its
  number, and the first that does not fit ends the connection. Both sides make new keys for each connection, so a code
  that leaks later does not open a recording of an earlier game.
- *Sending a host or player more than it can take*: the limits of this page.

**Not protected**

- *Whoever has the code* is a friend as far as the engine knows: they can join, and can send anything a player can. What
  arrives stays untrusted: the parser takes no length, kind or text on trust, and a game must check what a message asks
  for. Players share one code, so one who has it and also sits between another player and the host can pose as either.
- *Keeping others out.* One who floods the port can make newcomers slower. One who shares the address of a rightful
  player (the same household or relay) can get that address slowed or locked for 60 s, again and again. Who is in stays in.
- *That there is a table.* An open port can be found, and a probe can tell this protocol from others by when the
  connection is closed. Someone who recorded a friend's first message can send it again and
  gets the host's 48 bytes back, which say nothing to them; they cannot go on.
- *The first message's keys.* It carries nothing, but if the code leaks, a recorded handshake can be checked against it.
- *The host.* It sees and decides everything; players trust it.
- *Addresses, times and sizes* of messages are not hidden.
- *A machine that is taken over*, or another program that can read this one's memory, the screen or the clipboard.

## Opening to other machines

Off unless **both ask**: the game, with `"lan": true` in `network.json`, and whoever runs it, with `aether run --lan`. An
exported game is run by its player, so `network.json` decides there (a check run, `export --check`, never opens). Then:

- `net.host` listens at every IPv4 address of the machine, and `net.join` also takes the IPv4 address of another machine.
  IPv6 stays on `::1`: on one network every guest is in the same /64, which the limits count as one address.
  No name is looked up.
- **Near machines alone.** A connection from, or to, an address outside loopback, the private and link-local ranges
  (RFC 1918, RFC 3927, RFC 4193) and 100.64/10 (mesh networks between one's own machines) is closed or refused. Providers
  give 100.64/10 to their customers too, so **a connection from it is let in only where it comes in at an address out of it
  on a tunnel** (utun, tailscale; on Windows the adapter "Tailscale"), never on a network card; `net.addresses()` leaves a
  card's such address out. Joining one is not held to this: who types an address chose it. A commercial VPN's tunnel is
  a utun too: if it gives out addresses of 100.64/10, its other customers count as near, and the room code and the limits
  are what holds there. A port
  forwarded from the internet keeps the far side's address and is closed too. This is a fence, not a proof: behind a
  relay or a router that rewrites addresses, everybody looks near, and the room code and the limits above are what holds.
- The host's screen says whether the table is open and where: `net.addresses()`, in `ui()` alone like the code, so that
  this computer's addresses get into no save and no record.

On macOS an open table and a loopback table of two engines can both take one port, one at every address and one at
`127.0.0.1`; who then types `127.0.0.1` on that Mac reaches the loopback one. Give one of them another `port`.

Not tested on a real network yet: `tools/lan_test.sh` does it between two machines. The tests here run the open table
with its listener held on the loopback.

What the player is asked then, by the system (from the makers' documentation, not seen here):

- **macOS firewall** (System Settings, Network, Firewall). When it is on and a connection arrives for an app that is not
  in its list, an alert asks to allow or deny it, and until it is answered the connection is refused
  ([Apple](https://support.apple.com/guide/mac-help/mh34041/mac)). So the host's player is asked when the first guest
  knocks, not when the table opens: that guest's first try may fail.
- **macOS local network privacy** (macOS 15 and later). Connecting out to an address of the local network needs the
  player's permission, accepting a connection does not
  ([TN3179](https://developer.apple.com/documentation/technotes/tn3179-understanding-local-network-privacy)). So it is
  the guest who is asked. An exported game needs `NSLocalNetworkUsageDescription`, the sentence the question shows.
- **Windows Firewall.** The first time a program listens without a rule, a dialog asks to allow or block it; who cancels
  it, or is not an administrator, gets block rules, and is not asked again
  ([Microsoft](https://learn.microsoft.com/en-us/windows/security/operating-system-security/network-security/windows-firewall/rules)).
  A game has to say what to do then, or its export has to bring a rule.

## The sample

`samples/table`: a host and a guest, one figure and one die, and a guest who leaves and comes back. It tells the host's
player that whoever has the code is trusted; a game that shows a room code should say so too.

## In the simulation

- A carrier only queues. At the start of a tick the run takes up to 64 events or 4 MiB, records them with the inputs, and
  scripts hear them in `on_net` before their `update`. What a script sends leaves after the call.
- Nothing about a connection is an error in a script: that it is open, that it failed or ended are events, so a replay
  takes the same way through the game.
- **A call that the clock cuts** (250 ms of processor time) is the one thing here that the inputs do not decide: the same
  run elsewhere, or a replay, may not cut it. `sim.recording` lists such calls in `cut` with a warning, so whoever
  compares hashes asks there first, in both runs.
- A run whose inputs bring network events (`sim.input`, as `sim.recording` returns them) is a replay: `net.host` and
  `net.join` open nothing and what is sent goes nowhere.
- **While the game is paused** (`game.pause`) `on_net` runs, in every script, `always` or not: a chat goes on, and a player
  who leaves is noticed. What it changes in the world, it changes, at the tick at which the event arrived; physics,
  animation and `update` stand. Messages it posts to scripts that stand are dropped.
- The table outlasts `game.load_level` and `game.load`. `sim.reset`, `game.restart`, stop and quit leave it. A saved game
  does not hold it.
- Who is at the table is part of `sim.hash` while there is one.

## Limits

16 players; a player's message 64 KiB (up to 4 MiB if the host says so), the host's 4 MiB; 16 MiB waiting for one side;
64 events and 4 MiB per tick; 256 MiB of events in one record, each counted with 256 bytes besides its text.

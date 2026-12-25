// Two players at one table. The host's game decides what happens; a guest asks, and is told. One figure and one die.
//
// The host:  aether run --project samples/table --play, then "Host a table". It shows a room code.
// Between two computers of one network: both run with --lan as well, and the guest types the address the host shows.
// The guest: the same from a copy of this folder (a project is run by one engine): type or paste the code and press Enter.
// A guest who leaves may come back with the same code, and finds the table as it is now; the host's game knows them again.
// Both on one computer share the player's key only as guests: a second guest there needs `--identity FILE`.
//
// The code is a secret, so its field is `secret: true`: what is typed stays out of the run's record, saved games and
// ui.tree. The script gets it once, in "submit", hands it to net.join and keeps it nowhere. In a replay it is dots, and
// net.join opens nothing there, so the script does the same things.

const EDGE = 3
const STEPS: Record<string, [number, number]> = { Left: [-1, 0], Right: [1, 0], Up: [0, -1], Down: [0, 1] }

export default script({
  // table: this table's id; guest: who sat here last (net's `who`, not the name, which proves nothing).
  state: { x: 0, z: 0, roll: 0, roller: "", address: "localhost", news: "Nobody is at the table yet.", table: "", guest: "" },

  start() {
    aether.call("game.cursor", { free: true }) // the game is played by pointing
  },

  on_ui(event: UIEvent) {
    if (event.kind === "change" && event.name === "address") this.state.address = event.value
    if (event.kind === "submit" && event.name === "code" && net.peers().role === "") {
      net.join(this.state.address, { code: event.value, name: "Guest" })
      this.state.news = "Knocking…"
    }
    if (event.kind !== "click") return
    if (event.name === "Host a table") {
      net.host({ name: "Host", players: 1, table: this.state.table })
      this.state.news = "Waiting for a guest."
    } else if (event.name === "Leave") {
      net.leave()
      this.state.news = "You left the table."
    } else if (net.peers().role === "host") {
      this.do(event.name, "Host")
    } else {
      net.send(JSON.stringify({ want: event.name }))
    }
  },

  // The host alone: what either side asked for, done and told to all.
  do(what: string, who: string) {
    if (what === "Roll") {
      this.state.roll = 1 + Math.floor(Math.random() * 6)
      this.state.roller = who
      this.state.news = who + " rolled " + this.state.roll + "."
    } else if (Object.hasOwn(STEPS, what)) {
      const [dx, dz] = STEPS[what]
      this.state.x = Math.max(-EDGE, Math.min(EDGE, this.state.x + dx))
      this.state.z = Math.max(-EDGE, Math.min(EDGE, this.state.z + dz))
      this.state.news = who + " moved " + what.toLowerCase() + "."
    } else return
    this.tell()
  },

  tell() {
    this.place()
    const { x, z, roll, roller, news } = this.state
    net.send(JSON.stringify({ x, z, roll, roller, news }))
  },

  place() {
    find("/figure").transform.position = [this.state.x, 0.9, this.state.z]
  },

  on_net(event: NetEvent) {
    const host = net.peers().role === "host"
    if (event.type === "hosting") {
      this.state.table = event.table! // a saved game keeps it: the same guest is then the same another day
    } else if (event.type === "join" || event.type === "back") {
      this.state.news = event.name + (event.who === this.state.guest ? " is back." : " sat down.")
      this.state.guest = event.who!
      this.tell()
    } else if (event.type === "leave") {
      this.state.news = "The guest left. The table stays as it is."
    } else if (event.type === "joined") {
      this.state.news = "You are at " + event.name + "'s table."
    } else if (event.type === "lost" || event.type === "failed") {
      this.state.news = "Not at a table: " + event.reason + "."
    } else if (event.type === "message" && typeof event.data === "string") {
      // Whatever a guest sends is checked: it has the code, but it need not run this script.
      let said: any
      try { said = JSON.parse(event.data) } catch { return }
      if (host) this.do(String(said?.want), "Guest")
      else {
        this.state.x = Number(said.x)
        this.state.z = Number(said.z)
        this.state.roll = Number(said.roll)
        this.state.roller = String(said.roller)
        this.state.news = String(said.news)
        this.place()
      }
    }
  },

  ui() {
    const { role, peers } = net.peers()
    const together = peers.length > 0
    const die = this.state.roll ? "Die: " + this.state.roll + " (" + this.state.roller + ")" : "Die: not rolled"
    return ui.box({ modal: false, style: { flexDirection: "column", padding: 24, gap: 8, alignItems: "flex-start" } },
      ui.text(this.state.news, { style: { fontSize: 30 } }),
      ui.text(die, { style: { fontSize: 24 } }),
      role === "" && ui.button("Host a table"),
      role === "" && ui.text("Or join one: the address, the room code, then Enter."),
      role === "" && ui.field({ name: "address", value: this.state.address, style: { width: 420 } }),
      role === "" && ui.field({ name: "code", value: "", secret: true, placeholder: "Room code", style: { width: 420 } }),
      role === "host" && ui.text("Room code: " + net.code(), { style: { fontSize: 24 } }),
      role === "host" && ui.text("Whoever has the code is trusted: give it to friends only."),
      role === "host" && ui.text(net.addresses().length
        ? "Open to other computers on this network, at " + net.addresses().join("  or  ")
        : "Open to this computer only (aether run --lan opens it to your network)."),
      (role === "host" || together) && ui.box({ style: { flexDirection: "row", gap: 8 } },
        ui.button("Roll"), ui.button("Left"), ui.button("Up"), ui.button("Down"), ui.button("Right")),
      role !== "" && ui.button("Leave"),
    )
  },
})

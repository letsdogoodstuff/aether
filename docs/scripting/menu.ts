// A pause menu: Escape or the gamepad's start opens it. Put it on any entity: Script {"file": "scripts/menu.ts"}.
// The game stands still while it is open; this script goes on because it says always. The focus, keyboard, mouse and
// gamepad are the engine's work: a script only hears what was done, in on_ui.
export default script({
  always: true,
  state: { open: false, volume: 1 },
  set(open: boolean) {
    this.state.open = open
    aether.call("game.pause", { paused: open })
  },
  update() {
    if (!this.state.open && this.input.pressed("menu")) this.set(true)
  },
  on_ui(event) {
    if (!this.state.open) return
    if (event.kind === "back") this.set(false)
    if (event.kind === "change" && event.name === "volume") {
      this.state.volume = event.value
      aether.call("audio.volume", { volume: event.value })
    }
    if (event.kind !== "click") return
    if (event.name === "Continue") this.set(false)
    if (event.name === "Save") aether.call("game.save", { slot: "menu" })
    // With nothing saved yet the log says so, and the game goes on.
    if (event.name === "Load") aether.call("game.load", { slot: "menu" })
    if (event.name === "Quit to start") aether.call("game.restart")
    // Ends an exported game; in the editor it ends the run.
    if (event.name === "Quit") aether.call("game.quit")
  },
  // The return type is said here because this method reads this.state: the types of set() would be lost without it.
  ui(): UIElement | null {
    if (!this.state.open) return null
    const button = (label: string) => ui.button(label, { style: { width: 360, padding: 12, justifyContent: "center" } })
    // modal: the focus and the pointer stay in here.
    return ui.box(
      { modal: true, style: { flexDirection: "column", justifyContent: "center", alignItems: "center", gap: 16, backgroundColor: "#00000099" } },
      ui.text("Paused", { style: { fontSize: 64 } }),
      button("Continue"),
      button("Save"),
      button("Load"),
      ui.slider({ name: "volume", value: this.state.volume, max: 2, style: { width: 360, height: 24 } }),
      button("Quit to start"),
      button("Quit"),
    )
  },
})

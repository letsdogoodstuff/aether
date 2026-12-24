// Health, score and "You won" over the picture. Put it on any entity: Script {"file": "scripts/hud.ts", "params": {"goal": 3}}.
// Other scripts tell it what happened: scene.send("scored") or scene.send("hurt", 10).
// Lengths are in units of 1/1080 of the picture's height, so it looks the same at every size.
export default script({
  params: { goal: range(3, 1, 1000) },
  state: { health: 100, score: 0 },
  on_message(name, data) {
    if (name === "scored") this.state.score++
    if (name === "hurt") this.state.health = Math.max(0, this.state.health - data)
  },
  ui() {
    const { health, score } = this.state
    return ui.box(
      { style: { flexDirection: "column", alignItems: "flex-start", padding: 32, gap: 12 } },
      ui.text(`Score ${score} / ${this.params.goal}`, { name: "score", style: { fontSize: 40 } }),
      // A bar: a box, and in it another as wide as what is left.
      ui.box(
        { style: { width: 320, height: 24, backgroundColor: "#00000099", borderRadius: 4 } },
        ui.box({ name: "health", style: { width: `${health}%`, backgroundColor: "#d03030", borderRadius: 4 } }),
      ),
      // A box in the middle: over the whole picture, out of the column's way, with its child in the centre.
      score >= this.params.goal &&
        ui.box(
          { style: { position: "absolute", left: 0, top: 0, width: "100%", height: "100%", justifyContent: "center", alignItems: "center" } },
          ui.box(
            { name: "won", style: { padding: 48, backgroundColor: "#000000cc", borderColor: "#ffffff", borderWidth: 3, borderRadius: 16 } },
            ui.text("You won", { style: { fontSize: 96 } }),
          ),
        ),
    )
  },
})

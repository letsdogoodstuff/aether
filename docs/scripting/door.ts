// A door that slides open while a character is near. Put it on a sensor (Collider with sensor true) around the door:
// Script {"file": "scripts/door.ts", "params": {"door": "/house/door", "width": 1.5}}. The door: a kinematic body.
export default script({
  params: { door: entityRef("/house/door"), width: range(1.2, 0, 5), seconds: range(1, 0.1, 10) },
  state: { near: 0, open: 0, closedAt: 0 },
  start() {
    this.state.closedAt = this.params.door.transform.position[0]
  },
  on_enter(other) {
    if (other.has("CharacterController")) this.state.near++
  },
  on_leave(other) {
    if (other.has("CharacterController")) this.state.near--
  },
  update(dt) {
    const s = this.state, most = dt / this.params.seconds
    const step = Math.max(-most, Math.min(most, (s.near > 0 ? 1 : 0) - s.open))
    if (step === 0) return
    s.open += step
    const door = this.params.door.transform
    const [, y, z] = door.position
    door.position = [s.closedAt + s.open * this.params.width, y, z]
  },
})

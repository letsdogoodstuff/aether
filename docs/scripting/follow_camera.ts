// A third person camera: put it on the camera. Mouse and right stick turn it; a wall between keeps it in front.
export default script({
  params: { target: entityRef("/player"), distance: range(4, 1, 20), height: range(0.7, -2, 5) },
  state: { yaw: 0, pitch: -15 },
  update() {
    const [right, up] = this.input.look;
    this.state.yaw -= right;
    this.state.pitch = Math.max(-70, Math.min(60, this.state.pitch + up));
    const yaw = this.state.yaw * Math.PI / 180;
    const pitch = this.state.pitch * Math.PI / 180;
    const [tx, ty, tz] = this.params.target.transform.position;
    const head: Vec3 = [tx, ty + this.params.height, tz];
    // From the head backwards: a camera looks along its -z.
    const back: Vec3 = [Math.sin(yaw) * Math.cos(pitch), -Math.sin(pitch), Math.cos(yaw) * Math.cos(pitch)];
    const wall = aether.call("sim.raycast", { origin: head, direction: back, max_distance: this.params.distance, ignore: this.params.target.id });
    const far = wall.hit && wall.distance !== undefined ? Math.max(wall.distance - 0.2, 0.3) : this.params.distance;
    this.entity.transform.position = [head[0] + back[0] * far, head[1] + back[1] * far, head[2] + back[2] * far];
    const cy = Math.cos(yaw / 2), sy = Math.sin(yaw / 2), cp = Math.cos(pitch / 2), sp = Math.sin(pitch / 2);
    this.entity.transform.rotation = [cy * sp, sy * cp, -sy * sp, cy * cp];
  },
});

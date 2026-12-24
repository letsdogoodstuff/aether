// The player's figure: put it on an entity with a CharacterController. It walks where the camera looks.
export default script({
  params: { camera: entityRef("/camera"), speed: range(3, 0, 20), run: range(6, 0, 20) },
  update() {
    const [x, y] = this.input.move;
    const [, qy, , qw] = this.params.camera.transform.rotation;
    const yaw = 2 * Math.atan2(qy, qw);
    const speed = this.input.held("run") ? this.params.run : this.params.speed;
    const vx = (x * Math.cos(yaw) - y * Math.sin(yaw)) * speed;
    const vz = (-x * Math.sin(yaw) - y * Math.cos(yaw)) * speed;
    aether.call("sim.move", { entity: this.entity.id, velocity: [vx, 0, vz], jump: this.input.pressed("jump") });
    // The figure looks along its way (its front is +z).
    if (x !== 0 || y !== 0) {
      const to = Math.atan2(vx, vz);
      this.entity.transform.rotation = [0, Math.sin(to / 2), 0, Math.cos(to / 2)];
    }
  },
});

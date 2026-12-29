// Optional material for opaque or cutout illustrated figures. Works on ordinary
// MeshInstance3D surfaces in Forward+ as well as Aether's painted view.
// Shape the pigment, preserving real occlusion, lights and ground contact.
// For ray proxies use pigment, pattern and vertex_mode, with glow_lights off.
shader_type spatial;
render_mode cull_back, diffuse_lambert, specular_schlick_ggx;
uniform sampler2D pattern : source_color, hint_default_white, filter_linear_mipmap_anisotropic;
uniform vec4 pigment : source_color = vec4(1.);
// Zero keeps opaque textures opaque, even if their alpha stores extra data.
uniform float cutoff : hint_range(0.,1.) = 0.;
uniform int vertex_mode : hint_enum("Ignore","Linear","sRGB") = 0;
uniform int region : hint_enum("Fabric","Skin","Eyes","Hair","Leather","Metal") = 0;
uniform vec2 surface = vec2(.8,0.);
uniform vec3 toward_sun = vec3(.3,.85,.1);
uniform float amount : hint_range(0.,1.) = 1.;
uniform float face_fill : hint_range(0.,.5) = .115;
uniform float rim : hint_range(0.,1.) = .48;
uniform float daylight : hint_range(0.,1.) = 1.;
varying vec3 dye;

void vertex() {
	dye = vertex_mode == 0 ? vec3(1.) : COLOR.rgb;
	if (vertex_mode == 2) {
		dye = mix(dye / 12.92, pow((dye + .055) / 1.055,vec3(2.4)),step(vec3(.04045),dye));
	}
}

void fragment() {
	vec3 n = normalize((INV_VIEW_MATRIX * vec4(NORMAL,0.)).xyz);
	vec3 light_dir = normalize(toward_sun + vec3(.001,.24,0.));
	float angle = dot(n,light_dir);
	float contour = 1. - clamp(dot(NORMAL,VIEW),0.,1.);
	bool face = region == 1 || region == 2;
	float threshold = face ? -.24 : .07;
	float softness = max(face ? .22 : .075, .9 * fwidth(angle));
	float side = smoothstep(threshold-softness,threshold+softness,angle);
	vec4 cloth = texture(pattern,UV);
	// Keep opaque depth writes and avoid sorting eyelashes or hair as glass.
	if (cloth.a < cutoff) discard;
	vec3 base = cloth.rgb * pigment.rgb * dye;
	vec3 tint = face ? vec3(1.,.82,.85) : vec3(.69,.78,1.015);
	vec3 lit = face ? vec3(1.17,1.06,1.) : vec3(1.21,1.13,1.015);
	vec3 shade = base * mix(tint,lit,side);
	float outline = smoothstep(.79,.99,contour);
	shade *= 1. - (face ? .095 : .29) * outline;
	// One broad sheen in the hair, clipped before it can whiten the silhouette.
	if (region == 3) {
		float band = abs(n.y-.39-.11*angle);
		float ribbon = (1.-smoothstep(.064,.18+fwidth(n.y),band)) * (1.-outline);
		shade += ribbon * vec3(.042,.054,.11) * (.4+.6*side);
	}
	// The rim follows the part of the silhouette that faces the sky.
	float edge = smoothstep(.55,.84,contour) * smoothstep(-.09,.61,n.y);
	float strength = edge * rim * (face ? .38 : 1.);
	shade += strength * mix(vec3(.10,.17,.26),vec3(.29,.20,.12),daylight);
	ALBEDO = mix(base,shade,amount);
	METALLIC = surface.y;
	float soft = region == 3 ? .58 : (region == 4 ? .63 : .85);
	ROUGHNESS = mix(surface.x,mix(soft,.28,surface.y),amount);
	SPECULAR = mix(.5,face ? .07 : .18,amount);
	// A small view-only lift keeps dark eyes and skin readable in backlight.
	// Multiplication leaves lashes and the pupil dark. This isn't a GI source.
	float lift = face_fill * (region == 2 ? 1.58 : (face ? 1. : .06));
	EMISSION = amount * (base * lift * mix(.49,1.,daylight) + vec3(.043,.058,.085)*strength);
	// Keep small white catchlights legible without raising the eyelid ink.
	if (region == 2) {
		float point = smoothstep(.9,.99,min(base.r,min(base.g,base.b)));
		EMISSION += amount * vec3(.13,.14,.18) * point;
	}
}

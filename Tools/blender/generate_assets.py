# Builds the shooter's weapon, pickup and environment models in Blender, shades them with procedural node materials,
# bakes those into one PBR texture set per asset (albedo, packed occlusion/roughness/metallic, tangent normal,
# emissive) and exports each as a .glb under Assets/Models.
#
# Runs in a live Blender (sent over the Blender MCP socket) or headless:
#   blender -b --factory-startup --python generate_assets.py
#
# Axes: Blender +Y is the engine's forward (-Z after the glTF exporter's Y-up conversion), +Z is up, the grip or the
# floor contact point sits at the origin.

import math
import os

import bpy
import bmesh
import numpy as np
from mathutils import Euler, Matrix, Vector

OUTPUT_DIR = os.path.normpath(
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Assets", "Models")
    if "__file__" in globals()
    else r"C:\projects\Oxylus\OxylusShooter\Assets\Models"
)
SCENE_NAME = "OxylusAssets"


def srgb(hex_color):
    hex_color = hex_color.lstrip("#")
    channels = [int(hex_color[i : i + 2], 16) / 255.0 for i in (0, 2, 4)]
    linear = [c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4 for c in channels]
    return (*linear, 1.0)


# ---------------------------------------------------------------------------------------------------------------------
# context


def window():
    wm = bpy.context.window_manager
    return wm.windows[0] if wm and wm.windows else None


def override(obj=None, edit=False):
    win = window()
    kwargs = {}
    if win is not None:
        kwargs["window"] = win
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                kwargs["area"] = area
                kwargs["region"] = next(r for r in area.regions if r.type == "WINDOW")
                break

    if obj is not None:
        kwargs["active_object"] = obj
        kwargs["object"] = obj
        kwargs["selected_objects"] = [obj]
        kwargs["selected_editable_objects"] = [obj]
        if edit:
            kwargs["edit_object"] = obj

    return bpy.context.temp_override(**kwargs)


def fresh_scene():
    old = bpy.data.scenes.get(SCENE_NAME)
    if old is not None:
        for obj in list(old.objects):
            bpy.data.objects.remove(obj, do_unlink=True)
        if len(bpy.data.scenes) > 1:
            bpy.data.scenes.remove(old)

    bpy.data.orphans_purge(do_local_ids=True, do_linked_ids=False, do_recursive=True)
    scene = bpy.data.scenes.get(SCENE_NAME) or bpy.data.scenes.new(SCENE_NAME)
    win = window()
    if win is not None:
        win.scene = scene

    scene.render.engine = "CYCLES"
    scene.cycles.samples = 16
    scene.cycles.use_denoising = False
    try:
        prefs = bpy.context.preferences.addons["cycles"].preferences
        for backend in ("OPTIX", "CUDA", "HIP", "ONEAPI"):
            try:
                prefs.compute_device_type = backend
                prefs.get_devices()
                if any(d.type == backend for d in prefs.devices):
                    for d in prefs.devices:
                        d.use = True
                    scene.cycles.device = "GPU"
                    break
            except TypeError:
                continue
    except KeyError:
        pass

    scene.render.bake.margin = 8
    scene.render.bake.use_pass_direct = False
    scene.render.bake.use_pass_indirect = False
    scene.render.bake.use_pass_color = True

    world = bpy.data.worlds.get("OxylusAssetsWorld") or bpy.data.worlds.new("OxylusAssetsWorld")
    world.use_nodes = True
    background = world.node_tree.nodes.get("Background")
    if background is not None:
        background.inputs["Color"].default_value = srgb("#5C6E8A")
        background.inputs["Strength"].default_value = 0.6
    scene.world = world

    # the exporter writes whatever is selected anywhere in the file, a default cube included
    for other in bpy.data.scenes:
        if other is not scene:
            for layer in other.view_layers:
                for obj in other.objects:
                    obj.select_set(False, view_layer=layer)
    return scene


# ---------------------------------------------------------------------------------------------------------------------
# geometry


def make_object(scene, name, bm):
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    scene.collection.objects.link(obj)
    return obj


def place(obj, location, rotation, scale=(1.0, 1.0, 1.0)):
    obj.matrix_world = Matrix.LocRotScale(Vector(location), Euler(rotation), Vector(scale))


def box(scene, name, size, location, rotation=(0, 0, 0), material=None, bevel=0.0):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bmesh.ops.scale(bm, vec=Vector(size), verts=bm.verts)
    obj = make_object(scene, name, bm)
    finish(obj, location, rotation, material, bevel)
    return obj


def cylinder(scene, name, radius, depth, location, rotation=(0, 0, 0), material=None, segments=24, radius_top=None,
             bevel=0.0):
    bm = bmesh.new()
    bmesh.ops.create_cone(
        bm, cap_ends=True, cap_tris=False, segments=segments, radius1=radius,
        radius2=radius if radius_top is None else radius_top, depth=depth,
    )
    obj = make_object(scene, name, bm)
    finish(obj, location, rotation, material, bevel)
    return obj


def torus(scene, name, major, minor, location, rotation=(0, 0, 0), material=None, segments=32, sides=12,
          flatten=1.0):
    bm = bmesh.new()
    rings = []
    for i in range(segments):
        a = 2.0 * math.pi * i / segments
        ring = []
        for j in range(sides):
            b = 2.0 * math.pi * j / sides
            r = major + minor * math.cos(b)
            ring.append(bm.verts.new((r * math.cos(a), r * math.sin(a), minor * flatten * math.sin(b))))
        rings.append(ring)
    for i in range(segments):
        for j in range(sides):
            a, b = rings[i], rings[(i + 1) % segments]
            bm.faces.new((a[j], b[j], b[(j + 1) % sides], a[(j + 1) % sides]))
    obj = make_object(scene, name, bm)
    finish(obj, location, rotation, material, 0.0, smooth=True)
    return obj


def sphere(scene, name, radius, location, rotation=(0, 0, 0), material=None, subdivisions=3, scale=(1, 1, 1),
           smooth=True):
    bm = bmesh.new()
    bmesh.ops.create_icosphere(bm, subdivisions=subdivisions, radius=radius)
    bmesh.ops.scale(bm, vec=Vector(scale), verts=bm.verts)
    obj = make_object(scene, name, bm)
    finish(obj, location, rotation, material, 0.0, smooth=smooth)
    return obj


def crystal(scene, name, radius, height, location, rotation=(0, 0, 0), material=None):
    bm = bmesh.new()
    top = bm.verts.new((0, 0, height * 0.5))
    bottom = bm.verts.new((0, 0, -height * 0.5))
    ring = [bm.verts.new((radius * math.cos(a), radius * math.sin(a), 0)) for a in
            (2 * math.pi * k / 6 for k in range(6))]
    for k in range(6):
        bm.faces.new((ring[k], ring[(k + 1) % 6], top))
        bm.faces.new((ring[(k + 1) % 6], ring[k], bottom))
    obj = make_object(scene, name, bm)
    finish(obj, location, rotation, material, 0.0)
    return obj


def finish(obj, location, rotation, material, bevel, smooth=False):
    place(obj, location, rotation)
    if material is not None:
        obj.data.materials.append(material)

    if bevel > 0.0:
        modifier = obj.modifiers.new("bevel", "BEVEL")
        modifier.width = bevel
        modifier.segments = 2
        modifier.limit_method = "ANGLE"
        modifier.harden_normals = True

    for poly in obj.data.polygons:
        poly.use_smooth = smooth or bevel > 0.0


def join(scene, name, objects, default_bone=None):
    """Merges `objects` into one mesh. With `default_bone`, each part's vertices land in a vertex group named after its
    "bone" property (or `default_bone`), ready for an armature."""
    depsgraph = bpy.context.evaluated_depsgraph_get()
    bm = bmesh.new()
    materials = []
    groups = {}
    for obj in objects:
        first_vertex = len(bm.verts)
        evaluated = obj.evaluated_get(depsgraph)
        mesh = evaluated.to_mesh()
        mesh.transform(obj.matrix_world)
        remap = []
        for material in obj.data.materials:
            if material not in materials:
                materials.append(material)
            remap.append(materials.index(material))
        part = bmesh.new()
        part.from_mesh(mesh)
        for face in part.faces:
            face.material_index = remap[face.material_index] if remap else 0
        temp = bpy.data.meshes.new("tmp")
        part.to_mesh(temp)
        part.free()
        bm.from_mesh(temp)
        bpy.data.meshes.remove(temp)
        evaluated.to_mesh_clear()
        if default_bone is not None:
            bone = obj.get("bone", default_bone)
            groups.setdefault(bone, []).extend(range(first_vertex, len(bm.verts)))

    for obj in objects:
        bpy.data.objects.remove(obj, do_unlink=True)

    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    joined = make_object(scene, name, bm)
    for material in materials:
        joined.data.materials.append(material)

    for bone, indices in groups.items():
        joined.vertex_groups.new(name=bone).add(indices, 1.0, "REPLACE")

    return joined


# ---------------------------------------------------------------------------------------------------------------------
# procedural materials


def principled(nodes):
    node = nodes.get("Principled BSDF")
    if node is None:
        node = nodes.new("ShaderNodeBsdfPrincipled")
    return node


def surface(name, base, metallic, roughness, *, worn=None, noise_scale=60.0, brushed=False, bevel_radius=0.003,
            emission=None, grime=0.25, bump=0.12, carve=None, uv_space=False):
    """A procedural PBR surface. `worn` is the colour the edges wear down to, `brushed` stretches the roughness noise
    into lines along +Y, `carve` adds a tileable groove pattern ("tiles" or "ashlar") for the environment slabs."""
    material = bpy.data.materials.new(name)
    material.use_nodes = True
    tree = material.node_tree
    nodes, links = tree.nodes, tree.links
    bsdf = principled(nodes)
    output = nodes.get("Material Output")

    coords = nodes.new("ShaderNodeTexCoord")
    vector = coords.outputs["UV" if uv_space else "Object"]

    mapping = nodes.new("ShaderNodeMapping")
    links.new(vector, mapping.inputs["Vector"])
    if brushed:
        mapping.inputs["Scale"].default_value = (6.0, 220.0, 6.0) if not uv_space else (220.0, 6.0, 6.0)

    grain = nodes.new("ShaderNodeTexNoise")
    grain.inputs["Scale"].default_value = noise_scale
    grain.inputs["Detail"].default_value = 8.0
    grain.inputs["Roughness"].default_value = 0.62
    links.new(vector, grain.inputs["Vector"])

    streak = nodes.new("ShaderNodeTexNoise")
    streak.inputs["Scale"].default_value = 1.0
    streak.inputs["Detail"].default_value = 6.0
    links.new(mapping.outputs["Vector"], streak.inputs["Vector"])

    blotch = nodes.new("ShaderNodeTexNoise")
    blotch.inputs["Scale"].default_value = noise_scale * 0.12
    blotch.inputs["Detail"].default_value = 4.0
    links.new(vector, blotch.inputs["Vector"])

    # base colour: the requested colour, darkened in grimy blotches and lifted a little by the fine grain
    base_ramp = nodes.new("ShaderNodeValToRGB")
    base_ramp.color_ramp.elements[0].position = 0.35
    base_ramp.color_ramp.elements[1].position = 0.75
    base_ramp.color_ramp.elements[0].color = tuple(c * (1.0 - grime) for c in srgb(base)[:3]) + (1.0,)
    base_ramp.color_ramp.elements[1].color = srgb(base)
    links.new(blotch.outputs["Fac"], base_ramp.inputs["Fac"])

    grain_mix = nodes.new("ShaderNodeMix")
    grain_mix.data_type = "RGBA"
    grain_mix.blend_type = "OVERLAY"
    grain_mix.inputs["Factor"].default_value = 0.18
    links.new(base_ramp.outputs["Color"], grain_mix.inputs[6])
    links.new(grain.outputs["Color"], grain_mix.inputs[7])
    color_out = grain_mix.outputs[2]

    rough_math = nodes.new("ShaderNodeMapRange")
    rough_math.inputs["To Min"].default_value = max(roughness - 0.08, 0.04)
    rough_math.inputs["To Max"].default_value = min(roughness + 0.08, 1.0)
    links.new((streak if brushed else grain).outputs["Fac"], rough_math.inputs["Value"])
    rough_out = rough_math.outputs["Result"]

    # rounded edges: the Bevel node bends the shading normal, which the normal bake keeps, and its difference to the
    # true normal is the edge wear mask
    bevel = nodes.new("ShaderNodeBevel")
    bevel.samples = 16
    bevel.inputs["Radius"].default_value = bevel_radius
    geometry = nodes.new("ShaderNodeNewGeometry")
    dot = nodes.new("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    links.new(bevel.outputs["Normal"], dot.inputs[0])
    links.new(geometry.outputs["Normal"], dot.inputs[1])
    edge = nodes.new("ShaderNodeMapRange")
    edge.inputs["From Min"].default_value = 0.995
    edge.inputs["From Max"].default_value = 0.92
    links.new(dot.outputs["Value"], edge.inputs["Value"])
    edge_noise = nodes.new("ShaderNodeMath")
    edge_noise.operation = "MULTIPLY"
    links.new(edge.outputs["Result"], edge_noise.inputs[0])
    links.new(grain.outputs["Fac"], edge_noise.inputs[1])
    edge_mask = nodes.new("ShaderNodeMath")
    edge_mask.operation = "MULTIPLY"
    edge_mask.use_clamp = True
    edge_mask.inputs[1].default_value = 2.2
    links.new(edge_noise.outputs[0], edge_mask.inputs[0])

    if worn is not None:
        wear_mix = nodes.new("ShaderNodeMix")
        wear_mix.data_type = "RGBA"
        links.new(edge_mask.outputs[0], wear_mix.inputs["Factor"])
        links.new(color_out, wear_mix.inputs[6])
        wear_mix.inputs[7].default_value = srgb(worn)
        color_out = wear_mix.outputs[2]

        rough_wear = nodes.new("ShaderNodeMix")
        rough_wear.data_type = "FLOAT"
        links.new(edge_mask.outputs[0], rough_wear.inputs["Factor"])
        links.new(rough_out, rough_wear.inputs[2])
        rough_wear.inputs[3].default_value = max(roughness - 0.18, 0.08)
        rough_out = rough_wear.outputs[0]

    height = grain.outputs["Fac"]
    if carve is not None:
        height, groove = carve_pattern(nodes, links, coords.outputs["UV"], carve, grain)
        darken = nodes.new("ShaderNodeMix")
        darken.data_type = "RGBA"
        darken.blend_type = "MULTIPLY"
        links.new(groove, darken.inputs["Factor"])
        links.new(color_out, darken.inputs[6])
        darken.inputs[7].default_value = (0.35, 0.37, 0.42, 1.0)
        color_out = darken.outputs[2]

    bump_node = nodes.new("ShaderNodeBump")
    bump_node.inputs["Strength"].default_value = bump
    bump_node.inputs["Distance"].default_value = 0.02 if carve is not None else 0.002
    links.new(height, bump_node.inputs["Height"])
    links.new(bevel.outputs["Normal"], bump_node.inputs["Normal"])

    links.new(color_out, bsdf.inputs["Base Color"])
    links.new(rough_out, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = metallic
    links.new(bump_node.outputs["Normal"], bsdf.inputs["Normal"])

    if emission is not None:
        bsdf.inputs["Emission Color"].default_value = srgb(emission)
        bsdf.inputs["Emission Strength"].default_value = 1.0
        bsdf.inputs["Base Color"].default_value = srgb(emission)
        links.remove(bsdf.inputs["Base Color"].links[0])
        bsdf.inputs["Roughness"].default_value = 0.25
    else:
        bsdf.inputs["Emission Strength"].default_value = 0.0

    links.new(bsdf.outputs["BSDF"], output.inputs["Surface"])
    material["metallic"] = metallic
    return material


def carve_pattern(nodes, links, uv, kind, grain):
    """Grooves on a 0..1 uv square that tile seamlessly: a 2 x 2 slab grid for floors, staggered ashlar blocks for
    walls. Returns (height, groove mask)."""
    brick = nodes.new("ShaderNodeTexBrick")
    brick.inputs["Color1"].default_value = (1, 1, 1, 1)
    brick.inputs["Color2"].default_value = (1, 1, 1, 1)
    brick.inputs["Mortar"].default_value = (0, 0, 0, 1)
    brick.inputs["Mortar Size"].default_value = 0.012
    brick.inputs["Mortar Smooth"].default_value = 0.35
    brick.inputs["Bias"].default_value = 0.0
    if kind == "tiles":
        brick.offset = 0.0
        brick.inputs["Scale"].default_value = 1.0
        brick.inputs["Brick Width"].default_value = 0.5
        brick.inputs["Row Height"].default_value = 0.5
    else:
        brick.offset = 0.5
        brick.offset_frequency = 2
        brick.inputs["Scale"].default_value = 1.0
        brick.inputs["Brick Width"].default_value = 0.5
        brick.inputs["Row Height"].default_value = 0.25
    links.new(uv, brick.inputs["Vector"])

    height = nodes.new("ShaderNodeMath")
    height.operation = "MULTIPLY_ADD"
    links.new(grain.outputs["Fac"], height.inputs[0])
    height.inputs[1].default_value = 0.08
    links.new(brick.outputs["Fac"], height.inputs[2])

    groove = nodes.new("ShaderNodeMath")
    groove.operation = "SUBTRACT"
    groove.use_clamp = True
    groove.inputs[0].default_value = 1.0
    links.new(brick.outputs["Fac"], groove.inputs[1])
    return height.outputs[0], groove.outputs[0]


# ---------------------------------------------------------------------------------------------------------------------
# baking


def make_active(obj):
    win = window()
    view_layer = win.view_layer if win is not None else bpy.context.view_layer
    for other in obj.users_scene[0].objects:
        other.select_set(False, view_layer=view_layer)
    view_layer.objects.active = obj
    obj.select_set(True, view_layer=view_layer)


def uv_unwrap(obj, margin=0.02):
    make_active(obj)
    with override():
        bpy.ops.object.mode_set(mode="EDIT")
        bpy.ops.mesh.select_all(action="SELECT")
        bpy.ops.uv.smart_project(angle_limit=math.radians(60.0), island_margin=margin, scale_to_bounds=False)
        bpy.ops.object.mode_set(mode="OBJECT")


def new_image(name, size, is_data, is_float=False):
    old = bpy.data.images.get(name)
    if old is not None:
        bpy.data.images.remove(old)
    image = bpy.data.images.new(name, size, size, alpha=False, float_buffer=is_float)
    image.colorspace_settings.name = "Non-Color" if is_data else "sRGB"
    return image


def bake_into(obj, image, bake_type, **kwargs):
    for material in obj.data.materials:
        nodes = material.node_tree.nodes
        target = nodes.get("bake_target") or nodes.new("ShaderNodeTexImage")
        target.name = "bake_target"
        target.image = image
        nodes.active = target
        target.select = True

    make_active(obj)
    with override():
        bpy.ops.object.bake(type=bake_type, margin=8, use_clear=True, **kwargs)


def bake_through_emission(obj, image, source):
    """Bakes what `source(material, bsdf)` wires into the emission input, with nothing else lit. The diffuse colour
    pass can't be used for albedo: Cycles scales it by (1 - metallic), which turns every metal black."""
    saved = []
    for material in obj.data.materials:
        links = material.node_tree.links
        bsdf = principled(material.node_tree.nodes)
        color = bsdf.inputs["Emission Color"]
        old_link = color.links[0].from_socket if color.is_linked else None
        saved.append((links, bsdf, old_link, tuple(color.default_value), bsdf.inputs["Emission Strength"].default_value))
        if color.is_linked:
            links.remove(color.links[0])
        socket_or_value = source(material, bsdf)
        if isinstance(socket_or_value, bpy.types.NodeSocket):
            links.new(socket_or_value, color)
        else:
            color.default_value = socket_or_value
        bsdf.inputs["Emission Strength"].default_value = 1.0
    bake_into(obj, image, "EMIT")
    for links, bsdf, old_link, value, strength in saved:
        color = bsdf.inputs["Emission Color"]
        if color.is_linked:
            links.remove(color.links[0])
        if old_link is not None:
            links.new(old_link, color)
        color.default_value = value
        bsdf.inputs["Emission Strength"].default_value = strength


def base_color_source(material, bsdf):
    base = bsdf.inputs["Base Color"]
    return base.links[0].from_socket if base.is_linked else tuple(base.default_value)


def metallic_source(material, bsdf):
    m = material.get("metallic", 0.0)
    return (m, m, m, 1.0)


OCCLUSION_STRENGTH = 0.6


def bake_asset(obj, size, emission_strength):
    name = obj.name
    albedo = new_image(f"{name}_albedo", size, False)
    roughness = new_image(f"{name}_roughness", size, True)
    metallic = new_image(f"{name}_metallic", size, True)
    normal = new_image(f"{name}_normal", size, True)
    emissive = new_image(f"{name}_emissive", size, False)

    bake_through_emission(obj, albedo, base_color_source)
    bake_into(obj, roughness, "ROUGHNESS")
    bake_into(obj, normal, "NORMAL", normal_space="TANGENT")
    has_emission = any(principled(m.node_tree.nodes).inputs["Emission Strength"].default_value > 0.0
                       for m in obj.data.materials)
    if has_emission:
        bake_into(obj, emissive, "EMIT")
    bake_through_emission(obj, metallic, metallic_source)

    # contact shadows between the parts, multiplied into the albedo: the engine reads no occlusion map from the glb
    occlusion = new_image(f"{name}_occlusion", size, True)
    bake_into(obj, occlusion, "AO")
    albedo_px = np.empty(size * size * 4, dtype=np.float32)
    occlusion_px = np.empty(size * size * 4, dtype=np.float32)
    albedo.pixels.foreach_get(albedo_px)
    occlusion.pixels.foreach_get(occlusion_px)
    shade_px = 1.0 - OCCLUSION_STRENGTH * (1.0 - np.clip(occlusion_px, 0.0, 1.0))
    shade_px[3::4] = 1.0
    albedo.pixels.foreach_set(albedo_px * shade_px)
    bpy.data.images.remove(occlusion)

    # occlusion / roughness / metallic packed the way glTF reads them: R unused (1), G roughness, B metallic
    pixel_count = size * size * 4
    rough_px = np.empty(pixel_count, dtype=np.float32)
    metal_px = np.empty(pixel_count, dtype=np.float32)
    roughness.pixels.foreach_get(rough_px)
    metallic.pixels.foreach_get(metal_px)
    orm_px = np.ones(pixel_count, dtype=np.float32)
    orm_px[1::4] = rough_px[0::4]
    orm_px[2::4] = metal_px[0::4]
    orm = new_image(f"{name}_orm", size, True)
    orm.pixels.foreach_set(orm_px)

    for image in (albedo, orm, normal) + ((emissive,) if has_emission else ()):
        image.update()
        image.pack()

    bpy.data.images.remove(roughness)
    bpy.data.images.remove(metallic)
    if not has_emission:
        bpy.data.images.remove(emissive)
        emissive = None

    final = baked_material(name, albedo, orm, normal, emissive, emission_strength)
    obj.data.materials.clear()
    obj.data.materials.append(final)
    for poly in obj.data.polygons:
        poly.material_index = 0
    return final


def baked_material(name, albedo, orm, normal, emissive, emission_strength):
    material = bpy.data.materials.new(f"{name}_pbr")
    material.use_nodes = True
    tree = material.node_tree
    nodes, links = tree.nodes, tree.links
    bsdf = principled(nodes)

    def image_node(image, location):
        node = nodes.new("ShaderNodeTexImage")
        node.image = image
        node.location = location
        return node

    albedo_node = image_node(albedo, (-700, 300))
    links.new(albedo_node.outputs["Color"], bsdf.inputs["Base Color"])

    orm_node = image_node(orm, (-700, 0))
    separate = nodes.new("ShaderNodeSeparateColor")
    links.new(orm_node.outputs["Color"], separate.inputs["Color"])
    links.new(separate.outputs["Green"], bsdf.inputs["Roughness"])
    links.new(separate.outputs["Blue"], bsdf.inputs["Metallic"])

    normal_node = image_node(normal, (-700, -300))
    normal_map = nodes.new("ShaderNodeNormalMap")
    links.new(normal_node.outputs["Color"], normal_map.inputs["Color"])
    links.new(normal_map.outputs["Normal"], bsdf.inputs["Normal"])

    if emissive is not None:
        emissive_node = image_node(emissive, (-700, -600))
        links.new(emissive_node.outputs["Color"], bsdf.inputs["Emission Color"])
        bsdf.inputs["Emission Strength"].default_value = emission_strength
    else:
        bsdf.inputs["Emission Strength"].default_value = 0.0

    return material


def export(obj, relative_path):
    path = os.path.join(OUTPUT_DIR, relative_path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    make_active(obj)
    with override():
        bpy.ops.export_scene.gltf(
            filepath=path,
            export_format="GLB",
            use_selection=True,
            export_apply=True,
            export_yup=True,
            export_materials="EXPORT",
            export_image_format="AUTO",
            export_texcoords=True,
            export_normals=True,
            export_tangents=True,
            export_cameras=False,
            export_lights=False,
            export_animations=False,
        )
    print(f"exported {path}")


def build(scene, name, relative_path, parts, *, size=1024, emission_strength=6.0, uv_margin=0.015):
    obj = join(scene, name, parts)
    uv_unwrap(obj, uv_margin)
    bake_asset(obj, size, emission_strength)
    export(obj, relative_path)
    return obj


# ---------------------------------------------------------------------------------------------------------------------
# assets


def weapon_palette(prefix):
    """The shared readability palette: a pale bone ceramic shell over a near black chassis for value contrast against
    the dark arena, bright metals that catch rim light, and one saturated signal colour per weapon."""
    return {
        "ceramic": surface(f"{prefix}_ceramic", "#E6E1D4", 0.0, 0.46, worn="#FFFFFF", noise_scale=110.0, grime=0.14,
                           bevel_radius=0.004),
        "chassis": surface(f"{prefix}_chassis", "#14171D", 0.3, 0.68, worn="#454C5A", noise_scale=140.0, grime=0.2,
                           bevel_radius=0.003),
        "chrome": surface(f"{prefix}_chrome", "#CBD3DD", 1.0, 0.15, worn="#FFFFFF", brushed=True, grime=0.06,
                          bevel_radius=0.002),
        "gunmetal": surface(f"{prefix}_gunmetal", "#3A404A", 0.9, 0.36, worn="#8C96A4", brushed=True, grime=0.15),
        "rubber": surface(f"{prefix}_rubber", "#0B0C0F", 0.0, 0.88, worn="#23262C", noise_scale=260.0, grime=0.1,
                          bump=0.3),
        "glass": surface(f"{prefix}_glass", "#060B12", 0.0, 0.05, grime=0.0, bump=0.0),
    }


def along_y():
    return (math.radians(90), 0, 0)


def along_x():
    return (0, math.radians(90), 0)


# ---------------------------------------------------------------------------------------------------------------------
# detail geometry


def shade(obj, angle=38.0):
    """Smooth shading that keeps every edge sharper than `angle` degrees crisp."""
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    limit = math.radians(angle)
    for edge in bm.edges:
        edge.smooth = len(edge.link_faces) == 2 and edge.calc_face_angle(0.0) < limit
    for face in bm.faces:
        face.smooth = True
    bm.to_mesh(obj.data)
    bm.free()
    return obj


def detail_finish(obj, location, rotation, material, bevel, angle=38.0):
    place(obj, location, rotation)
    if material is not None:
        obj.data.materials.append(material)
    shade(obj, angle)
    if bevel > 0.0:
        modifier = obj.modifiers.new("bevel", "BEVEL")
        modifier.width = bevel
        modifier.segments = 2
        modifier.limit_method = "ANGLE"
        modifier.angle_limit = math.radians(angle)
        modifier.harden_normals = True
    return obj


def lathe(scene, name, profile, location=(0, 0, 0), material=None, segments=24, bevel=0.0, rotation=(0, 0, 0),
          angle=38.0, caps=True):
    """Revolves `profile`, a list of (y, radius), around the +Y axis: barrels, flares, stepped collars, bells."""
    bm = bmesh.new()
    rings = []
    for y, r in profile:
        if r <= 1e-6:
            rings.append([bm.verts.new((0.0, y, 0.0))])
        else:
            rings.append([bm.verts.new((r * math.cos(2 * math.pi * j / segments), y,
                                        r * math.sin(2 * math.pi * j / segments))) for j in range(segments)])
    for a, b in zip(rings, rings[1:]):
        if len(a) == 1 and len(b) == 1:
            continue
        for j in range(segments):
            k = (j + 1) % segments
            if len(a) == 1:
                bm.faces.new((a[0], b[j], b[k]))
            elif len(b) == 1:
                bm.faces.new((a[j], a[k], b[0]))
            else:
                bm.faces.new((a[j], a[k], b[k], b[j]))
    for ring in (rings[0], rings[-1]):
        if caps and len(ring) > 1:
            bm.faces.new(ring)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    obj = make_object(scene, name, bm)
    return detail_finish(obj, location, rotation, material, bevel, angle)


def plate(scene, name, outline, width, location=(0, 0, 0), material=None, bevel=0.0, rotation=(0, 0, 0),
          width_end=None, angle=38.0):
    """Extrudes `outline`, a closed side silhouette of (y, z) points, along X by `width`, centred on the YZ plane.
    `width_end` tapers the far (+Y most) end: the width is interpolated along Y."""
    bm = bmesh.new()
    ys = [y for y, _ in outline]
    y_lo, y_hi = min(ys), max(ys)

    def half(y):
        if width_end is None or y_hi - y_lo < 1e-9:
            return width * 0.5
        t = (y - y_lo) / (y_hi - y_lo)
        return (width + (width_end - width) * t) * 0.5

    left = [bm.verts.new((-half(y), y, z)) for y, z in outline]
    right = [bm.verts.new((half(y), y, z)) for y, z in outline]
    bm.faces.new(left)
    bm.faces.new(list(reversed(right)))
    count = len(outline)
    for i in range(count):
        k = (i + 1) % count
        bm.faces.new((left[i], left[k], right[k], right[i]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    obj = make_object(scene, name, bm)
    return detail_finish(obj, location, rotation, material, bevel, angle)


def pipe(scene, name, points, radius, material=None, segments=8, radius_end=None, closed=False):
    """A round tube swept along `points`: cables, conduits, guards, coils."""
    points = [Vector(p) for p in points]
    bm = bmesh.new()
    rings = []
    count = len(points)
    normal = None
    for i, point in enumerate(points):
        before = points[i - 1] if (i > 0 or closed) else point
        after = points[(i + 1) % count] if (i < count - 1 or closed) else point
        tangent = (after - before).normalized()
        if normal is None:
            normal = tangent.cross(Vector((0, 0, 1)))
            if normal.length < 1e-4:
                normal = tangent.cross(Vector((1, 0, 0)))
        normal = (normal - tangent * normal.dot(tangent)).normalized()
        binormal = tangent.cross(normal)
        t = i / max(count - 1, 1)
        r = radius if radius_end is None else radius + (radius_end - radius) * t
        rings.append([bm.verts.new(point + (normal * math.cos(2 * math.pi * j / segments) +
                                            binormal * math.sin(2 * math.pi * j / segments)) * r)
                      for j in range(segments)])
    pairs = list(zip(rings, rings[1:])) + ([(rings[-1], rings[0])] if closed else [])
    for a, b in pairs:
        for j in range(segments):
            k = (j + 1) % segments
            bm.faces.new((a[j], a[k], b[k], b[j]))
    if not closed:
        bm.faces.new(rings[0])
        bm.faces.new(rings[-1])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    obj = make_object(scene, name, bm)
    return detail_finish(obj, (0, 0, 0), (0, 0, 0), material, 0.0, 50.0)


def helix_points(center, radius, y0, y1, turns, steps_per_turn=16, phase=0.0):
    cx, cz = center
    steps = max(int(turns * steps_per_turn), 2)
    return [(cx + radius * math.cos(phase + 2 * math.pi * turns * i / steps), y0 + (y1 - y0) * i / steps,
             cz + radius * math.sin(phase + 2 * math.pi * turns * i / steps)) for i in range(steps + 1)]


def ring_points(center, radius, y, steps=24):
    cx, cz = center
    return [(cx + radius * math.cos(2 * math.pi * i / steps), y, cz + radius * math.sin(2 * math.pi * i / steps))
            for i in range(steps)]


def gear(scene, name, outer, inner, teeth, depth, location, material=None, bevel=0.0, bore=0.0):
    """A toothed disc around +Y: knurled collars, selector wheels, cooling crowns."""
    profile = []
    for i in range(teeth * 4):
        a = 2 * math.pi * i / (teeth * 4)
        r = outer if i % 4 in (0, 1) else inner
        profile.append((r * math.cos(a), r * math.sin(a)))
    bm = bmesh.new()
    front = [bm.verts.new((x, depth * 0.5, z)) for x, z in profile]
    back = [bm.verts.new((x, -depth * 0.5, z)) for x, z in profile]
    count = len(profile)
    for i in range(count):
        k = (i + 1) % count
        bm.faces.new((front[i], front[k], back[k], back[i]))
    if bore > 0.0:
        hole_front = [bm.verts.new((bore * math.cos(2 * math.pi * i / count), depth * 0.5,
                                    bore * math.sin(2 * math.pi * i / count))) for i in range(count)]
        hole_back = [bm.verts.new((v.co.x, -depth * 0.5, v.co.z)) for v in hole_front]
        for i in range(count):
            k = (i + 1) % count
            bm.faces.new((front[i], front[k], hole_front[k], hole_front[i]))
            bm.faces.new((back[i], back[k], hole_back[k], hole_back[i]))
            bm.faces.new((hole_front[i], hole_front[k], hole_back[k], hole_back[i]))
    else:
        bm.faces.new(front)
        bm.faces.new(back)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    obj = make_object(scene, name, bm)
    return detail_finish(obj, location, (0, 0, 0), material, bevel, 30.0)


def bolt_head(scene, name, radius, height, location, rotation=(0, 0, 0), material=None):
    return cylinder(scene, name, radius, height, location, rotation, material, 6, bevel=radius * 0.18)


def radial(count, fn, phase=0.0):
    """Calls `fn(angle, index)` around a circle and collects what it returns."""
    made = []
    for i in range(count):
        result = fn(phase + 2 * math.pi * i / count, i)
        made.extend(result if isinstance(result, (list, tuple)) else [result])
    return made


def tag_all(parts, bone):
    for part in parts:
        part["bone"] = bone
    return parts


def pistol_grip(scene, p, m, top, lean=18.0, length=0.118, depth=0.05, width=0.036, accent=None):
    """A contoured grip hanging from `top` (y, z): finger swells on the front strap, a palm swell and beavertail at
    the back, ribbed rubber side panels, a metal butt cap with a lanyard pin."""
    y0, z0 = top
    back = math.tan(math.radians(lean))

    def at(t, forward):
        # t runs 0 at the top to 1 at the butt, forward is the offset toward the muzzle
        return (y0 - back * length * t + forward, z0 - length * t)

    front = [at(0.0, depth * 0.5), at(0.1, depth * 0.54), at(0.2, depth * 0.44), at(0.34, depth * 0.56),
             at(0.48, depth * 0.44), at(0.62, depth * 0.55), at(0.76, depth * 0.45), at(0.9, depth * 0.52),
             at(1.0, depth * 0.48)]
    rear = [at(1.0, -depth * 0.5), at(0.8, -depth * 0.56), at(0.55, -depth * 0.62), at(0.3, -depth * 0.56),
            at(0.12, -depth * 0.6), at(0.0, -depth * 0.78), at(-0.06, -depth * 0.5)]
    p.append(plate(scene, "grip", front + rear, width, material=m["chassis"], bevel=0.006))
    for side in (-1, 1):
        panel = [at(0.14, depth * 0.3), at(0.9, depth * 0.3), at(0.9, -depth * 0.36), at(0.14, -depth * 0.36)]
        p.append(plate(scene, "grip_panel", panel, 0.004, (side * (width * 0.5 + 0.001), 0, 0), m["rubber"], 0.0015))
        for i in range(9):
            t = 0.2 + i * 0.08
            y, z = at(t, -depth * 0.03)
            p.append(box(scene, "grip_rib", (0.003, depth * 0.56, 0.0035), (side * (width * 0.5 + 0.004), y, z),
                         (math.radians(-lean), 0, 0), m["rubber"], 0.001))
        y, z = at(0.07, 0.0)
        p.append(bolt_head(scene, "grip_screw", 0.0045, 0.004, (side * (width * 0.5 + 0.002), y, z), along_x(),
                           m["chrome"]))
    cap = [at(0.97, depth * 0.56), at(1.06, depth * 0.52), at(1.06, -depth * 0.56), at(0.97, -depth * 0.6)]
    p.append(plate(scene, "grip_cap", cap, width + 0.004, material=accent or m["gunmetal"], bevel=0.003))
    y, z = at(1.09, -depth * 0.2)
    p.append(pipe(scene, "lanyard", ring_points((0.0, z), 0.007, y, 14), 0.0016, m["chrome"], 6, closed=True))


def trigger_group(scene, p, m, origin, span=0.07, drop=0.036):
    """A trigger guard bow and a curved trigger blade. `origin` (y, z) is the rear top corner of the guard."""
    y0, z0 = origin
    bow = [(0.0, y0, z0), (0.0, y0 + 0.004, z0 - drop * 0.7), (0.0, y0 + span * 0.2, z0 - drop),
           (0.0, y0 + span * 0.75, z0 - drop), (0.0, y0 + span, z0 - drop * 0.55), (0.0, y0 + span + 0.004, z0)]
    p.append(pipe(scene, "trigger_guard", bow, 0.0038, m["gunmetal"], 8))
    blade = [(y0 + span * 0.36, z0), (y0 + span * 0.5, z0), (y0 + span * 0.42, z0 - drop * 0.42),
             (y0 + span * 0.5, z0 - drop * 0.72), (y0 + span * 0.42, z0 - drop * 0.74),
             (y0 + span * 0.3, z0 - drop * 0.4)]
    p.append(plate(scene, "trigger", blade, 0.008, material=m["chrome"], bevel=0.0015))


def rail(scene, p, m, y0, y1, z, width=0.022, pitch=0.014):
    """A slotted accessory rail: a dovetail bar with evenly cut recoil lugs."""
    length = y1 - y0
    middle = (y0 + y1) * 0.5
    p.append(box(scene, "rail_base", (width * 0.72, length, 0.006), (0, middle, z), material=m["gunmetal"],
                 bevel=0.0015))
    count = max(int(length / pitch), 1)
    for i in range(count):
        y = y0 + pitch * (i + 0.5)
        p.append(box(scene, "rail_lug", (width, pitch * 0.56, 0.0052), (0, y, z + 0.0054), material=m["chassis"],
                     bevel=0.0012))


def vent_row(scene, p, dark, glow, x, y0, pitch, count, z, size=(0.004, 0.03, 0.007), tilt=0.0, glow_every=1):
    """Slots cut into a flank: a dark recess with an emissive core behind every `glow_every`-th one."""
    for i in range(count):
        y = y0 + pitch * i
        p.append(box(scene, "vent", size, (x, y, z), (math.radians(tilt), 0, 0), dark, 0.0012))
        if glow is not None and i % glow_every == 0:
            inner = (size[0] * 1.2, size[1] * 0.7, size[2] * 0.42)
            p.append(box(scene, "vent_glow", inner, (x, y, z), (math.radians(tilt), 0, 0), glow))


def bolt_row(scene, p, material, points, radius=0.0038, rotation=None):
    for point in points:
        p.append(bolt_head(scene, "bolt", radius, radius * 0.9, point, rotation or along_x(), material))


def void_repeater_parts(scene):
    """VOID REPEATER, the rapid primary and the one magazine fed firearm. A forward heavy carbine: a stepped ceramic
    upper over a black lower, a hexagonal shroud whose flanks are cut with cyan lit cooling slots, a baffled chrome
    muzzle brake, low iron sights and a skeleton stock. The curved orange magazine in its brass well is the
    most saturated thing on the gun, the charging handle rides the left flank. Grip at the origin, bore axis
    z 0.012, muzzle at y 0.70. Bones: "mag" the magazine, "bolt" the charging handle."""
    m = weapon_palette("vr")
    magazine = surface("vr_magazine", "#E8742A", 0.65, 0.32, worn="#FFC08A", noise_scale=90.0, grime=0.1)
    brass = surface("vr_brass", "#C99A3C", 1.0, 0.22, worn="#FFE3A0", brushed=True, grime=0.1)
    glow = surface("vr_glow", "#00F0FF", 0.0, 0.3, emission="#00F0FF")
    z = 0.012
    p = []

    # upper receiver: a stepped wedge, tall over the breech and cut down toward the shroud
    upper = [(-0.15, -0.004), (-0.15, 0.038), (-0.132, 0.056), (0.05, 0.056), (0.075, 0.05), (0.17, 0.05),
             (0.178, 0.04), (0.178, -0.004)]
    p.append(plate(scene, "upper", upper, 0.056, material=m["ceramic"], bevel=0.005))
    p.append(plate(scene, "upper_spine", [(-0.13, 0.056), (-0.122, 0.064), (0.04, 0.064), (0.05, 0.056)], 0.034,
                   material=m["ceramic"], bevel=0.003))
    for side in (-1, 1):
        cheek = [(-0.118, 0.006), (-0.118, 0.034), (-0.1, 0.046), (0.03, 0.046), (0.05, 0.034), (0.05, 0.006)]
        p.append(plate(scene, "upper_cheek", cheek, 0.004, (side * 0.029, 0, 0), m["chassis"], 0.0015))
        p.append(box(scene, "panel_line", (0.002, 0.2, 0.0016), (side * 0.0315, -0.03, 0.026), material=m["chrome"]))
        bolt_row(scene, p, m["chrome"], [(side * 0.031, y, 0.04) for y in (-0.105, 0.035)], 0.0034)
        bolt_row(scene, p, m["chrome"], [(side * 0.031, y, 0.012) for y in (-0.105, -0.03, 0.035)], 0.003)

    # the ejection port on the right flank shows the chrome bolt carrier, a dust cover hinges under it
    p.append(box(scene, "ejection_port", (0.004, 0.072, 0.022), (0.0292, 0.105, 0.03), material=m["chassis"],
                 bevel=0.002))
    p.append(box(scene, "bolt_carrier", (0.004, 0.058, 0.014), (0.03, 0.105, 0.03), material=m["chrome"],
                 bevel=0.0015))
    p.append(box(scene, "dust_cover", (0.003, 0.076, 0.012), (0.0315, 0.105, 0.012), (0, math.radians(-14), 0),
                 m["gunmetal"], 0.0015))
    p.append(cylinder(scene, "cover_hinge", 0.0026, 0.078, (0.031, 0.105, 0.0185), along_y(), m["chrome"], 8))
    p.append(box(scene, "deflector", (0.008, 0.014, 0.018), (0.031, 0.062, 0.03), (0, 0, math.radians(18)),
                 m["ceramic"], 0.002))

    # lower receiver, the magazine well and the fire selector
    lower = [(-0.135, -0.004), (0.165, -0.004), (0.165, -0.022), (0.1, -0.03), (0.1, -0.052), (0.024, -0.052),
             (0.016, -0.04), (-0.05, -0.04), (-0.07, -0.02), (-0.135, -0.02)]
    p.append(plate(scene, "lower", lower, 0.05, material=m["chassis"], bevel=0.004))
    p.append(plate(scene, "mag_well", [(0.022, -0.046), (0.102, -0.046), (0.106, -0.07), (0.018, -0.066)], 0.046,
                   material=brass, bevel=0.003))
    for side in (-1, 1):
        p.append(box(scene, "well_flare", (0.004, 0.07, 0.008), (side * 0.0245, 0.062, -0.066),
                     (0, side * math.radians(-12), 0), brass, 0.0015))
        bolt_row(scene, p, m["chrome"], [(side * 0.026, y, -0.03) for y in (-0.03, 0.006)], 0.003)
    p.append(cylinder(scene, "selector_hub", 0.007, 0.004, (-0.027, -0.012, -0.014), along_x(), m["chrome"], 12,
                      bevel=0.001))
    p.append(box(scene, "selector_lever", (0.003, 0.02, 0.005), (-0.03, -0.004, -0.011), (math.radians(-22), 0, 0),
                 brass, 0.001))
    p.append(box(scene, "mag_release", (0.004, 0.012, 0.012), (0.0275, 0.012, -0.03), material=brass, bevel=0.0015))
    p.append(plate(scene, "serial_plate", [(-0.115, -0.006), (-0.075, -0.006), (-0.075, -0.016), (-0.115, -0.016)],
                   0.0016, (0.0258, 0, 0), brass, 0.0006))

    # top rail with a two dot rear sight
    rail(scene, p, m, -0.122, 0.168, 0.067, 0.022, 0.0145)
    for side in (-1, 1):
        p.append(box(scene, "rear_sight_ear", (0.004, 0.012, 0.016), (side * 0.0075, -0.09, 0.082), material=m["gunmetal"],
                     bevel=0.001))
    p.append(box(scene, "rear_sight_base", (0.024, 0.02, 0.006), (0, -0.09, 0.075), material=m["gunmetal"], bevel=0.0015))
    p.append(box(scene, "rear_sight_dot", (0.002, 0.002, 0.004), (0.0075, -0.0965, 0.086), material=glow))
    p.append(box(scene, "rear_sight_dot", (0.002, 0.002, 0.004), (-0.0075, -0.0965, 0.086), material=glow))
    p.append(plate(scene, "front_sight", [(0.438, 0.058), (0.452, 0.058), (0.449, 0.078), (0.441, 0.078)], 0.004,
                   material=m["gunmetal"], bevel=0.001))
    p.append(box(scene, "front_sight_dot", (0.0022, 0.0022, 0.004), (0, 0.4435, 0.076), material=glow))

    # shroud: a hexagonal sleeve with a ceramic top cover, lit cooling slots, radiator rings and a gas tube
    p.append(cylinder(scene, "shroud", 0.033, 0.3, (0, 0.33, z), along_y(), m["chassis"], 6, bevel=0.004))
    p.append(lathe(scene, "shroud_nut", [(0.176, 0.036), (0.184, 0.039), (0.196, 0.039), (0.2, 0.035)], (0, 0, z),
                   m["gunmetal"], 12, bevel=0.0015))
    p.append(gear(scene, "shroud_knurl", 0.0405, 0.0385, 18, 0.008, (0, 0.19, z), m["chrome"]))
    cover = [(0.2, 0.04), (0.2, 0.052), (0.215, 0.058), (0.425, 0.058), (0.455, 0.044), (0.455, 0.04)]
    p.append(plate(scene, "shroud_cover", cover, 0.03, material=m["ceramic"], bevel=0.003))
    rail(scene, p, m, 0.22, 0.42, 0.061, 0.02, 0.0145)
    for side in (-1, 1):
        vent_row(scene, p, m["gunmetal"], glow, side * 0.0288, 0.228, 0.0375, 7, z, (0.0045, 0.026, 0.0085), 0.0, 1)
        for row in (-1, 1):
            vent_row(scene, p, m["gunmetal"], None, side * 0.0228, 0.246, 0.0375, 6, z + row * 0.0226,
                     (0.014, 0.014, 0.0035))
        p.append(box(scene, "shroud_strake", (0.003, 0.26, 0.004), (side * 0.0296, 0.335, z - 0.0118),
                     material=m["chrome"], bevel=0.001))
    for i in range(5):
        y = 0.492 + i * 0.011
        p.append(lathe(scene, "radiator_ring", [(y, 0.0125), (y, 0.0265 - i * 0.0018), (y + 0.0045, 0.0265 -
                                                                                        i * 0.0018),
                                                (y + 0.0045, 0.0125)], (0, 0, z), m["gunmetal"], 16, bevel=0.0008))
    p.append(pipe(scene, "gas_tube", [(0, 0.19, 0.047), (0, 0.2, 0.05), (0, 0.46, 0.05), (0, 0.475, 0.038),
                                      (0, 0.478, 0.03)], 0.0042, m["chrome"], 8))
    p.append(box(scene, "gas_block", (0.03, 0.03, 0.04), (0, 0.478, 0.022), material=m["gunmetal"], bevel=0.004))
    bolt_row(scene, p, m["chrome"], [(side * 0.0158, 0.478, 0.03) for side in (-1, 1)], 0.0034)

    # barrel and the baffled brake
    barrel = [(0.17, 0.0135), (0.55, 0.0135), (0.556, 0.0115), (0.6, 0.0115), (0.604, 0.016), (0.612, 0.019),
              (0.7, 0.019), (0.7, 0.0075), (0.62, 0.0075)]
    p.append(lathe(scene, "barrel", barrel, (0, 0, z), m["chrome"], 20, bevel=0.0008))
    for i, y in enumerate((0.626, 0.648, 0.67)):
        for side in (-1, 1):
            p.append(box(scene, "brake_port", (0.012, 0.011, 0.02), (side * 0.0155, y, z), material=m["chassis"],
                         bevel=0.0015))
        p.append(box(scene, "brake_top_port", (0.012, 0.009, 0.008), (0, y, z + 0.0168), material=m["chassis"],
                     bevel=0.001))
    p.append(lathe(scene, "crown", [(0.69, 0.0205), (0.698, 0.0205), (0.702, 0.0175), (0.702, 0.009)], (0, 0, z),
                   m["gunmetal"], 20, caps=False))
    p.append(cylinder(scene, "bore", 0.0062, 0.004, (0, 0.6995, z), along_y(), m["chassis"], 12))

    # hand stop and a ribbed underside where the left hand closes
    stop = [(0.2, -0.02), (0.3, -0.02), (0.292, -0.05), (0.262, -0.058), (0.214, -0.04)]
    p.append(plate(scene, "hand_stop", stop, 0.034, material=m["chassis"], bevel=0.004))
    for i in range(6):
        p.append(box(scene, "stop_rib", (0.037, 0.005, 0.005), (0, 0.222 + i * 0.012, -0.046 - (i - 2.5) ** 2 *
                                                                 -0.0006 - 0.004), material=m["rubber"],
                     bevel=0.001))
    p.append(box(scene, "under_rail", (0.02, 0.13, 0.008), (0, 0.39, -0.024), material=m["gunmetal"], bevel=0.002))
    for i in range(7):
        p.append(box(scene, "under_lug", (0.024, 0.009, 0.005), (0, 0.336 + i * 0.018, -0.029), material=m["chassis"],
                     bevel=0.001))

    # the reload port: a curved box magazine with ribs, a witness window and a floor plate
    mag = [(0.036, -0.05), (0.094, -0.05), (0.106, -0.092), (0.126, -0.15), (0.066, -0.164), (0.05, -0.105)]
    mag_parts = [plate(scene, "magazine", mag, 0.03, material=magazine, bevel=0.004)]
    for i in range(5):
        t = i / 4
        y = 0.075 + t * 0.022
        zz = -0.072 - t * 0.066
        mag_parts.append(box(scene, "mag_rib", (0.033, 0.046, 0.004), (0, y, zz), (math.radians(14), 0, 0), magazine,
                             0.0012))
    for side in (-1, 1):
        mag_parts.append(box(scene, "mag_window", (0.002, 0.007, 0.05), (side * 0.0156, 0.108, -0.118),
                             (math.radians(18), 0, 0), glow))
    mag_parts.append(plate(scene, "mag_floor", [(0.058, -0.158), (0.132, -0.142), (0.136, -0.156), (0.062, -0.174)],
                           0.036, material=m["chassis"], bevel=0.003))
    mag_parts.append(box(scene, "mag_tab", (0.014, 0.012, 0.006), (0, 0.139, -0.158), (math.radians(14), 0, 0),
                         brass, 0.0015))
    p.extend(tag_all(mag_parts, "mag"))

    # charging handle on the left flank, racked by the reload clip
    bolt_parts = [box(scene, "charging_slide", (0.006, 0.05, 0.012), (-0.0305, 0.02, 0.03), material=m["gunmetal"],
                      bevel=0.0015)]
    bolt_parts.append(lathe(scene, "charging_knob", [(0.0, 0.0045), (0.004, 0.008), (0.014, 0.008), (0.017, 0.006),
                                                     (0.017, 0.0)], (-0.033, 0.02, 0.03), brass, 12,
                            rotation=(0, 0, math.radians(90))))
    p.extend(tag_all(bolt_parts, "bolt"))
    p.append(box(scene, "charging_track", (0.003, 0.11, 0.008), (-0.0292, 0.045, 0.03), material=m["chassis"],
                 bevel=0.001))

    # skeleton stock: a buffer tube, two struts, a ceramic cheek riser and a ribbed butt pad
    p.append(lathe(scene, "buffer_tube", [(-0.3, 0.0125), (-0.15, 0.0125), (-0.15, 0.016), (-0.142, 0.016)],
                   (0, 0, 0.026), m["gunmetal"], 16, bevel=0.0008))
    p.append(gear(scene, "castle_nut", 0.0195, 0.0172, 8, 0.012, (0, -0.156, 0.026), m["chrome"]))
    p.append(box(scene, "lower_strut", (0.012, 0.19, 0.011), (0, -0.228, -0.026), (math.radians(-6), 0, 0),
                 m["chrome"], 0.003))
    p.append(plate(scene, "cheek_riser", [(-0.292, 0.036), (-0.292, 0.05), (-0.28, 0.058), (-0.17, 0.058),
                                          (-0.162, 0.05), (-0.162, 0.036)], 0.032, material=m["ceramic"],
                   bevel=0.004))
    butt = [(-0.305, 0.058), (-0.33, 0.052), (-0.338, -0.04), (-0.326, -0.058), (-0.3, -0.058), (-0.3, 0.02)]
    p.append(plate(scene, "butt", butt, 0.04, material=m["chassis"], bevel=0.005))
    for i in range(8):
        p.append(box(scene, "butt_rib", (0.036, 0.005, 0.008), (0, -0.3405, 0.04 - i * 0.0125), material=m["rubber"],
                     bevel=0.0015))
    p.append(cylinder(scene, "sling_socket", 0.0075, 0.044, (0, -0.31, -0.03), along_x(), m["chrome"], 12,
                      bevel=0.001))
    p.append(box(scene, "stock_latch", (0.016, 0.03, 0.006), (0, -0.2, 0.008), (math.radians(-10), 0, 0), brass,
                 0.0015))

    pistol_grip(scene, p, m, (-0.026, -0.022), accent=brass)
    trigger_group(scene, p, m, (-0.004, -0.04), 0.03, 0.032)

    # a lit conduit feeds the shroud from the receiver along the right flank
    p.append(pipe(scene, "conduit", [(0.0295, 0.15, -0.004), (0.034, 0.17, -0.002), (0.036, 0.2, 0.0),
                                     (0.0335, 0.215, 0.004)], 0.0032, glow, 8))
    for y in (0.152, 0.213):
        p.append(cylinder(scene, "conduit_ferrule", 0.0046, 0.008, (0.0318, y, 0.0 if y > 0.2 else -0.004),
                          along_y(), brass, 8))
    return p


def void_repeater(scene):
    return build(scene, "void_repeater", os.path.join("weapons", "void_repeater.glb"), void_repeater_parts(scene),
                 size=2048, emission_strength=7.0)


def cross_plate(scene, name, outline, thickness, location, material=None, bevel=0.0):
    """A plate whose (x, z) outline faces down the barrel, `thickness` deep along Y: fins, face plates, bulkheads."""
    return plate(scene, name, outline, thickness, location, material, bevel, rotation=(0, 0, math.radians(90)))


def arch(half_width, shoulder, top, base=0.0, notch=0.0):
    """A fin outline: flat base, sloped shoulders, an optional centre notch."""
    points = [(-half_width, base), (-half_width, shoulder), (-half_width * 0.62, top)]
    if notch > 0.0:
        points += [(-half_width * 0.2, top), (0.0, top - notch), (half_width * 0.2, top)]
    points += [(half_width * 0.62, top), (half_width, shoulder), (half_width, base)]
    return points


def side_handle(scene, p, m, at, length=0.085, radius=0.014):
    """A knurled vertical handle on a short arm, for the left hand. `at` is where the arm leaves the body."""
    x, y, z = at
    reach = -0.024 if x < 0 else 0.024
    p.append(box(scene, "handle_arm", (abs(reach) + 0.01, 0.022, 0.016), (x + reach * 0.5, y, z), material=m["gunmetal"],
                 bevel=0.004))
    hx = x + reach
    profile = [(-length, radius * 0.9), (-length + 0.006, radius * 1.12), (-length + 0.012, radius),
               (-0.014, radius), (-0.008, radius * 1.15), (0.0, radius * 1.15), (0.004, radius * 0.7)]
    p.append(lathe(scene, "handle", profile, (hx, y, z + 0.004), m["chassis"], 14, 0.0015,
                   rotation=(math.radians(90), 0, 0)))
    for i in range(6):
        zz = z - 0.02 - i * 0.0095
        p.append(pipe(scene, "handle_ring", [(hx + (radius + 0.0012) * math.cos(a), y + (radius + 0.0012) *
                                              math.sin(a), zz) for a in (2 * math.pi * k / 14 for k in range(14))],
                      0.0016, m["rubber"], 5, closed=True))
    p.append(bolt_head(scene, "handle_bolt", 0.005, 0.004, (hx, y, z + 0.0105), (0, 0, 0), m["chrome"]))


def abyssal_launcher_parts(scene):
    """ABYSSAL LAUNCHER, the heavy. A graphite tube in ceramic armour under a crown of notched copper radiator fins
    and a carry handle, with an amber heat core caged in its flank windows: a heat sink weapon, nothing to reload.
    The bell mouth carries eight chrome petals around a lit throat, the breech ends in a vaned exhaust. Grip at
    the origin, bore axis z 0.075, muzzle at y 0.6."""
    m = weapon_palette("al")
    copper = surface("al_copper", "#D07A3C", 0.95, 0.24, worn="#FFC9A0", brushed=True, grime=0.12)
    glow = surface("al_glow", "#FF8A00", 0.0, 0.3, emission="#FF9A1A")
    z = 0.075
    p = []

    # the tube: stepped collars, a breech band and the bell mouth
    tube = [(0.02, 0.05), (0.03, 0.056), (0.07, 0.056), (0.076, 0.062), (0.34, 0.062), (0.348, 0.055),
            (0.5, 0.055), (0.506, 0.06), (0.53, 0.06), (0.536, 0.066), (0.575, 0.074), (0.598, 0.074),
            (0.6, 0.068), (0.6, 0.046), (0.54, 0.04)]
    p.append(lathe(scene, "tube", tube, (0, 0, z), m["chassis"], 28, bevel=0.0012))
    p.append(lathe(scene, "mouth_ring", [(0.566, 0.0745), (0.572, 0.079), (0.596, 0.079), (0.602, 0.0745)], (0, 0, z),
                   m["chrome"], 28, bevel=0.001, caps=False))
    p.append(cylinder(scene, "throat", 0.04, 0.006, (0, 0.552, z), along_y(), glow, 24))
    p.append(lathe(scene, "throat_cone", [(0.5, 0.012), (0.552, 0.03), (0.556, 0.03), (0.556, 0.0)], (0, 0, z),
                   m["gunmetal"], 20))

    def petal(a, i):
        x, zz = 0.058 * math.cos(a), 0.058 * math.sin(a)
        return box(scene, "petal", (0.008, 0.05, 0.02), (x, 0.574, z + zz), (0, -a + math.radians(90), 0),
                   m["chrome"], 0.002)

    p.extend(radial(8, petal, math.radians(22.5)))

    def muzzle_bolt(a, i):
        return bolt_head(scene, "muzzle_bolt", 0.0042, 0.004, (0.0795 * math.cos(a), 0.584, z + 0.0795 * math.sin(a)),
                         (0, -a + math.radians(90), 0), m["gunmetal"])

    p.extend(radial(8, muzzle_bolt))
    for y in (0.378, 0.412, 0.446, 0.48):
        p.append(lathe(scene, "barrel_rib", [(y, 0.055), (y + 0.003, 0.0615), (y + 0.012, 0.0615), (y + 0.015, 0.055)],
                       (0, 0, z), m["gunmetal"], 28, bevel=0.0008))

    # ceramic armour over the flanks, each with a window onto the amber core and a ladder of vents
    for side in (-1, 1):
        shell = [(0.082, -0.05), (0.082, 0.028), (0.1, 0.05), (0.31, 0.05), (0.336, 0.028), (0.336, -0.034),
                 (0.316, -0.05)]
        p.append(plate(scene, "armour", shell, 0.012, (side * 0.068, 0, z), m["ceramic"], 0.004))
        p.append(box(scene, "core_window", (0.004, 0.12, 0.034), (side * 0.0745, 0.2, z + 0.004), material=m["glass"],
                     bevel=0.003))
        p.append(box(scene, "core_light", (0.003, 0.11, 0.022), (side * 0.0765, 0.2, z + 0.004), material=glow))
        for i in range(5):
            p.append(box(scene, "window_bar", (0.006, 0.005, 0.04), (side * 0.0772, 0.152 + i * 0.024, z + 0.004),
                         material=m["gunmetal"], bevel=0.0012))
        vent_row(scene, p, m["chassis"], glow, side * 0.0752, 0.112, 0.022, 9, z - 0.034, (0.004, 0.014, 0.008), 20.0,
                 2)
        p.append(box(scene, "armour_trim", (0.003, 0.25, 0.004), (side * 0.0748, 0.21, z + 0.034),
                     material=m["chrome"], bevel=0.001))
        bolt_row(scene, p, m["chrome"], [(side * 0.0745, y, z + zz) for y in (0.098, 0.322) for zz in (0.03, -0.036)],
                 0.004)
        p.append(plate(scene, "warning_plate", [(0.262, -0.008), (0.31, -0.008), (0.31, -0.03), (0.262, -0.03)],
                       0.0016, (side * 0.0746, 0, z), copper, 0.0006))

    # radiator crown: notched copper fins on a gunmetal spine, a chrome carry handle bridging them
    for i in range(11):
        y = 0.088 + i * 0.024
        height = 0.106 + 0.008 * math.sin(i / 10 * math.pi)
        p.append(cross_plate(scene, "fin", arch(0.056, 0.074, height, 0.05, 0.01), 0.0058, (0, y, z), copper,
                             0.0012))
    p.append(box(scene, "fin_spine", (0.02, 0.27, 0.012), (0, 0.208, z + 0.066), material=m["gunmetal"],
                 bevel=0.003))
    for side in (-1, 1):
        p.append(pipe(scene, "fin_rod", [(side * 0.04, 0.08, z + 0.078), (side * 0.04, 0.336, z + 0.078)], 0.0032,
                      m["chrome"], 8))
    handle = [(0, 0.07, z + 0.1), (0, 0.078, z + 0.136), (0, 0.1, z + 0.148), (0, 0.31, z + 0.148),
              (0, 0.334, z + 0.136), (0, 0.342, z + 0.1)]
    p.append(pipe(scene, "carry_handle", handle, 0.0085, m["chrome"], 10))
    p.append(lathe(scene, "handle_sleeve", [(0.14, 0.0115), (0.146, 0.0128), (0.264, 0.0128), (0.27, 0.0115)],
                   (0, 0, z + 0.148), m["rubber"], 12))
    for y in (0.07, 0.342):
        p.append(box(scene, "handle_foot", (0.03, 0.022, 0.016), (0, y, z + 0.092), material=m["gunmetal"],
                     bevel=0.004))

    # breech: the vaned exhaust and its heat stained ring
    p.append(lathe(scene, "exhaust", [(0.03, 0.05), (0.012, 0.058), (-0.012, 0.058), (-0.018, 0.05), (-0.018, 0.04),
                                      (0.02, 0.034)], (0, 0, z), m["gunmetal"], 24, bevel=0.0012))
    p.append(lathe(scene, "exhaust_ring", [(-0.02, 0.059), (-0.014, 0.063), (0.0, 0.063), (0.004, 0.059)], (0, 0, z),
                   copper, 24, bevel=0.0008, caps=False))
    p.append(cylinder(scene, "exhaust_glow", 0.03, 0.004, (0, 0.016, z), along_y(), glow, 20))

    def vane(a, i):
        return box(scene, "exhaust_vane", (0.003, 0.03, 0.036), (0.022 * math.cos(a), -0.002, z + 0.022 * math.sin(a)),
                   (0, -a, 0), m["chrome"], 0.001)

    p.extend(radial(6, vane))
    p.append(cylinder(scene, "exhaust_hub", 0.009, 0.036, (0, -0.002, z), along_y(), m["chrome"], 12, bevel=0.002))

    # ladder sight on the left shoulder and a feed line from the core to the mouth
    for dz in (0.0, 0.034):
        p.append(box(scene, "sight_bar", (0.004, 0.004, 0.04) if dz == 0.0 else (0.004, 0.03, 0.004),
                     (-0.062, 0.36 if dz == 0.0 else 0.375, z + 0.085 + dz * 0.5), material=m["chrome"]))
    p.append(box(scene, "sight_post", (0.004, 0.004, 0.04), (-0.062, 0.39, z + 0.085), material=m["chrome"]))
    p.append(box(scene, "sight_notch", (0.01, 0.003, 0.008), (-0.062, 0.375, z + 0.094), material=glow))
    p.append(pipe(scene, "feed_line", [(0.06, 0.33, z - 0.03), (0.066, 0.36, z - 0.04), (0.066, 0.46, z - 0.04),
                                       (0.058, 0.5, z - 0.028)], 0.005, copper, 8))
    for y in (0.345, 0.49):
        p.append(cylinder(scene, "feed_clamp", 0.0072, 0.012, (0.0655, y, z - 0.038), along_y(), m["chrome"], 8))

    # lower frame, grip and the left hand's handle
    frame = [(-0.108, 0.012), (-0.108, 0.04), (-0.09, 0.052), (0.07, 0.052), (0.086, 0.036), (0.086, 0.02),
             (0.05, 0.008), (-0.03, 0.008)]
    p.append(plate(scene, "lower_frame", frame, 0.058, material=m["gunmetal"], bevel=0.005))
    for side in (-1, 1):
        bolt_row(scene, p, m["chrome"], [(side * 0.03, y, 0.034) for y in (-0.08, 0.0, 0.06)], 0.0036)
    p.append(box(scene, "safety", (0.008, 0.016, 0.008), (-0.031, -0.05, 0.03), material=copper, bevel=0.002))
    pistol_grip(scene, p, m, (-0.07, 0.014), length=0.112, accent=copper)
    trigger_group(scene, p, m, (-0.044, 0.01), 0.07, 0.034)
    side_handle(scene, p, m, (-0.064, 0.2, z - 0.022))
    return p


def abyssal_launcher(scene):
    return build(scene, "abyssal_launcher", os.path.join("weapons", "abyssal_launcher.glb"),
                 abyssal_launcher_parts(scene), size=2048, emission_strength=8.0)


def singularity_needle_parts(scene):
    """SINGULARITY NEEDLE, the precision piece. A thin ceramic spine carries a chrome needle through four gold
    accelerator coils, each wound in copper and standing off the spine on struts, behind a stack of blue anodised
    cooling plates, sighted over a low rear leaf. Coils and plates say energy and cooldown, there is no magazine. Grip at
    the origin, needle axis z 0.088, tip at y 0.84."""
    m = weapon_palette("sn")
    gold = surface("sn_gold", "#E0AE48", 1.0, 0.18, worn="#FFF0B0", brushed=True, grime=0.06)
    copper = surface("sn_copper", "#C8703A", 1.0, 0.3, worn="#FFC9A0", brushed=True, grime=0.1)
    anodised = surface("sn_anodised", "#2E58A8", 0.85, 0.3, worn="#8FB4FF", brushed=True, grime=0.1)
    blue = surface("sn_blue", "#2F8CFF", 0.0, 0.25, emission="#3C9BFF")
    crimson = surface("sn_crimson", "#FF1E38", 0.0, 0.25, emission="#FF2440")
    z = 0.1
    axis = z - 0.012
    p = []

    receiver = [(-0.138, 0.064), (-0.138, 0.118), (-0.118, 0.137), (0.07, 0.137), (0.092, 0.128), (0.118, 0.128),
                (0.118, 0.064)]
    p.append(plate(scene, "receiver", receiver, 0.05, material=m["ceramic"], bevel=0.005))
    belly = [(-0.12, 0.064), (0.112, 0.064), (0.112, 0.05), (0.06, 0.04), (-0.1, 0.04)]
    p.append(plate(scene, "belly", belly, 0.044, material=m["chassis"], bevel=0.004))
    for side in (-1, 1):
        inset = [(-0.11, 0.076), (-0.11, 0.112), (-0.096, 0.125), (0.05, 0.125), (0.066, 0.112), (0.066, 0.076)]
        p.append(plate(scene, "receiver_inset", inset, 0.003, (side * 0.026, 0, 0), m["chassis"], 0.0012))
        p.append(box(scene, "charge_bar", (0.0024, 0.14, 0.006), (side * 0.0282, -0.02, 0.1), material=m["glass"]))
        for i in range(8):
            p.append(box(scene, "charge_cell", (0.003, 0.012, 0.0044), (side * 0.0286, -0.082 + i * 0.0178, 0.1),
                         material=blue if i < 6 else crimson))
        bolt_row(scene, p, m["chrome"], [(side * 0.0272, y, zz) for y in (-0.1, 0.056) for zz in (0.082, 0.118)],
                 0.0032)
        p.append(box(scene, "panel_line", (0.002, 0.16, 0.0016), (side * 0.0258, -0.02, 0.07), material=gold))

    # the spine and the needle it carries
    spine = [(0.118, 0.1), (0.118, 0.126), (0.6, 0.118), (0.64, 0.108), (0.64, 0.1)]
    p.append(plate(scene, "spine", spine, 0.024, material=m["ceramic"], bevel=0.003, width_end=0.014))
    p.append(box(scene, "spine_inlay", (0.006, 0.48, 0.003), (0, 0.37, 0.1235), (math.radians(-0.95), 0, 0), gold))
    needle = [(0.11, 0.0125), (0.3, 0.0125), (0.306, 0.0105), (0.62, 0.0105), (0.626, 0.0085), (0.74, 0.0075),
              (0.746, 0.0058), (0.84, 0.0006)]
    p.append(lathe(scene, "needle", needle, (0, 0, axis), m["chrome"], 16))
    for i, y in enumerate((0.34, 0.45, 0.56, 0.67)):
        r = 0.047 - i * 0.005
        accent = crimson if i % 2 else blue
        p.append(torus(scene, "coil", r, 0.0085, (0, y, axis), along_y(), gold, 36, 12))
        p.append(pipe(scene, "coil_winding", [
            (r * math.cos(a) + 0.0105 * math.cos(a) * math.cos(8 * a), y + 0.0105 * math.sin(8 * a),
             axis + r * math.sin(a) + 0.0105 * math.sin(a) * math.cos(8 * a))
            for a in (2 * math.pi * k / 96 for k in range(96))], 0.0016, copper, 5, closed=True))
        p.append(torus(scene, "coil_core", r * 0.58, 0.0056, (0, y, axis), along_y(), accent, 28, 8))
        for a in (math.radians(55), math.radians(125)):
            top = (r * math.cos(a) * 0.4, y, axis + 0.0335)
            p.append(pipe(scene, "coil_strut", [(r * math.cos(a), y, axis + r * math.sin(a)), top], 0.0028,
                          m["chrome"], 6))
        p.append(box(scene, "coil_saddle", (0.022, 0.016, 0.008), (0, y, 0.103), material=m["gunmetal"],
                     bevel=0.002))
        p.append(lathe(scene, "coil_guide", [(y - 0.008, 0.0105), (y - 0.006, 0.0155), (y + 0.006, 0.0155),
                                             (y + 0.008, 0.0105)], (0, 0, axis), m["gunmetal"], 14, bevel=0.0006))
    p.append(lathe(scene, "tip_collar", [(0.736, 0.0075), (0.74, 0.012), (0.75, 0.012), (0.754, 0.0058)],
                   (0, 0, axis), gold, 14, bevel=0.0006))

    # the heat sink: octagonal anodised plates on a lit core, cinched by four tie rods
    for i in range(8):
        p.append(cylinder(scene, "cool_plate", 0.04 - 0.0016 * abs(i - 3.5), 0.005, (0, 0.134 + i * 0.0205, z),
                          (math.radians(90), math.radians(22.5), 0), anodised, 8, bevel=0.0012))
    p.append(cylinder(scene, "cool_core", 0.014, 0.17, (0, 0.205, z), along_y(), blue, 14))
    for a in (45, 135, 225, 315):
        x, zz = 0.03 * math.cos(math.radians(a)), 0.03 * math.sin(math.radians(a))
        p.append(pipe(scene, "tie_rod", [(x, 0.124, z + zz), (x, 0.29, z + zz)], 0.0022, m["chrome"], 6))
        p.append(bolt_head(scene, "tie_nut", 0.0042, 0.006, (x, 0.293, z + zz), along_y(), gold))

    # capacitor bank slung under the spine
    for i in range(6):
        y = 0.33 + i * 0.03
        p.append(lathe(scene, "capacitor", [(0.0, 0.0), (0.0, 0.0078), (0.016, 0.0078), (0.018, 0.006), (0.02, 0.006),
                                            (0.02, 0.0)], (0.0, y, 0.0985), gold if i % 2 else m["gunmetal"], 10,
                       rotation=(math.radians(90), 0, 0)))
    p.append(pipe(scene, "capacitor_bus", [(0.0105, 0.325, 0.094), (0.0105, 0.49, 0.094)], 0.0018, copper, 6))

    # low iron sights on the rail: a notched rear leaf and a lit blade out on the spine
    for side in (-1, 1):
        p.append(box(scene, "rear_sight_ear", (0.004, 0.01, 0.014), (side * 0.007, -0.08, z + 0.052), material=m["gunmetal"],
                     bevel=0.001))
    p.append(box(scene, "rear_sight_base", (0.022, 0.016, 0.005), (0, -0.08, z + 0.046), material=m["gunmetal"],
                 bevel=0.001))
    p.append(plate(scene, "front_sight", [(0.57, 0.118), (0.59, 0.118), (0.586, 0.136), (0.576, 0.136)], 0.004,
                   material=m["gunmetal"], bevel=0.001))
    p.append(box(scene, "front_sight_dot", (0.0022, 0.0022, 0.004), (0, 0.5795, 0.134), material=blue))
    rail(scene, p, m, -0.1, 0.07, z + 0.039, 0.02, 0.0142)

    # thumbhole stock: two struts, a ceramic cheek piece on a riser and a ribbed butt
    p.append(lathe(scene, "stock_tube", [(-0.33, 0.009), (-0.138, 0.009), (-0.138, 0.013), (-0.13, 0.013)],
                   (0, 0, z + 0.008), m["chrome"], 12, bevel=0.0006))
    p.append(box(scene, "stock_strut", (0.012, 0.19, 0.01), (0, -0.232, 0.056), (math.radians(7), 0, 0),
                 m["chrome"], 0.003))
    cheek = [(-0.3, 0.114), (-0.3, 0.121), (-0.292, 0.126), (-0.2, 0.126), (-0.192, 0.121), (-0.192, 0.114)]
    p.append(plate(scene, "cheek_piece", cheek, 0.022, material=m["ceramic"], bevel=0.004))
    for y in (-0.275, -0.205):
        p.append(cylinder(scene, "cheek_post", 0.0035, 0.01, (0, y, 0.113), (0, 0, 0), gold, 8))
    butt = [(-0.335, 0.136), (-0.362, 0.13), (-0.372, 0.04), (-0.36, 0.022), (-0.335, 0.022), (-0.335, 0.09)]
    p.append(plate(scene, "butt", butt, 0.036, material=m["chassis"], bevel=0.005))
    for i in range(9):
        p.append(box(scene, "butt_rib", (0.032, 0.005, 0.007), (0, -0.3745, 0.122 - i * 0.0115), material=m["rubber"],
                     bevel=0.0012))
    p.append(lathe(scene, "monopod", [(0.0, 0.0), (0.0, 0.007), (0.03, 0.007), (0.032, 0.0095), (0.036, 0.0095),
                                      (0.036, 0.0)], (0, -0.345, 0.022), gold, 10, rotation=(math.radians(-90), 0, 0)))

    pistol_grip(scene, p, m, (-0.068, 0.044), length=0.108, depth=0.046, width=0.032, accent=gold)
    trigger_group(scene, p, m, (-0.044, 0.04), 0.066, 0.032)

    # the fore grip the left hand takes, with its clamp
    fore = [(0.058, 0.04), (0.11, 0.04), (0.104, -0.012), (0.092, -0.024), (0.07, -0.024), (0.06, -0.012)]
    p.append(plate(scene, "fore_grip", fore, 0.028, material=m["gunmetal"], bevel=0.005))
    for i in range(5):
        p.append(box(scene, "fore_rib", (0.031, 0.036, 0.004), (0, 0.083, 0.024 - i * 0.0095), material=m["rubber"],
                     bevel=0.0012))
    bolt_row(scene, p, gold, [(side * 0.0148, 0.084, 0.036) for side in (-1, 1)], 0.0034)
    return p


def singularity_needle(scene):
    return build(scene, "singularity_needle", os.path.join("weapons", "singularity_needle.glb"),
                 singularity_needle_parts(scene), size=2048, emission_strength=8.0)


def the_maw_parts(scene):
    """THE MAW, the close range scatter cannon. Short and square: four stepped barrels behind a chrome face plate
    ringed with fangs, each bore lit red, under a perforated ceramic heat shield and fed from a stacked crown of
    copper and gunmetal cooling discs. The disc stack is its heat sink, there is no shell port. A ribbed slide on
    two chrome rods takes the left hand. Grip at the origin, axis z 0.07, face plate at y 0.42."""
    m = weapon_palette("mw")
    copper = surface("mw_copper", "#D07A3C", 0.95, 0.24, worn="#FFC9A0", brushed=True, grime=0.12)
    glow = surface("mw_glow", "#FF3A1E", 0.0, 0.3, emission="#FF4426")
    z = 0.07
    p = []

    receiver = [(-0.085, 0.028), (-0.085, 0.096), (-0.066, 0.118), (0.1, 0.118), (0.12, 0.104), (0.12, 0.024),
                (0.02, 0.024)]
    p.append(plate(scene, "receiver", receiver, 0.098, material=m["chassis"], bevel=0.007))
    shell = [(-0.07, 0.118), (-0.06, 0.13), (0.086, 0.13), (0.1, 0.118)]
    p.append(plate(scene, "shell", shell, 0.074, material=m["ceramic"], bevel=0.004))
    p.append(plate(scene, "shell_ridge", [(-0.05, 0.13), (-0.044, 0.137), (0.07, 0.137), (0.078, 0.13)], 0.022,
                   material=m["ceramic"], bevel=0.002))
    for side in (-1, 1):
        cheek = [(-0.068, 0.04), (-0.068, 0.09), (-0.054, 0.104), (0.09, 0.104), (0.104, 0.09), (0.104, 0.04)]
        p.append(plate(scene, "cheek", cheek, 0.004, (side * 0.05, 0, 0), m["ceramic"], 0.002))
        vent_row(scene, p, m["chassis"], glow, side * 0.0528, -0.04, 0.02, 7, 0.072, (0.004, 0.011, 0.03), 0.0, 2)
        bolt_row(scene, p, m["chrome"], [(side * 0.0522, y, zz) for y in (-0.058, 0.094) for zz in (0.05, 0.094)],
                 0.004)

    # cooling crown: toothed discs, copper and gunmetal in turn, on a fluted core
    p.append(lathe(scene, "drum_core", [(0.12, 0.05), (0.128, 0.054), (0.224, 0.054), (0.232, 0.05)], (0, 0, z),
                   m["gunmetal"], 20, bevel=0.001))
    for i in range(7):
        p.append(gear(scene, "drum_disc", 0.077 - 0.002 * abs(i - 3), 0.068, 16, 0.0085, (0, 0.134 + i * 0.0152, z),
                      copper if i % 2 == 0 else m["gunmetal"], 0.0012))
    for a in (45, 135, 225, 315):
        x, zz = 0.06 * math.cos(math.radians(a)), 0.06 * math.sin(math.radians(a))
        p.append(pipe(scene, "drum_rod", [(x, 0.118, z + zz), (x, 0.238, z + zz)], 0.003, m["chrome"], 6))
        p.append(bolt_head(scene, "drum_nut", 0.005, 0.006, (x, 0.24, z + zz), along_y(), m["chrome"]))

    # four stepped barrels, a banded cluster, and the fanged face plate
    for x in (-0.026, 0.026):
        for dz in (-0.026, 0.026):
            barrel = [(0.232, 0.0225), (0.3, 0.0225), (0.304, 0.0205), (0.39, 0.0205), (0.394, 0.0232),
                      (0.426, 0.0232), (0.426, 0.0165), (0.3, 0.0165)]
            p.append(lathe(scene, "barrel", barrel, (x, 0, z + dz), m["gunmetal"], 18, bevel=0.0008))
            p.append(cylinder(scene, "bore_glow", 0.0135, 0.004, (x, 0.404, z + dz), along_y(), glow, 14))
            p.append(lathe(scene, "choke", [(0.404, 0.0165), (0.424, 0.0125), (0.428, 0.0125), (0.428, 0.0165)],
                           (x, 0, z + dz), m["chassis"], 14, caps=False))
    face = [(-0.058, -0.046), (-0.058, 0.046), (-0.046, 0.058), (0.046, 0.058), (0.058, 0.046), (0.058, -0.046),
            (0.046, -0.058), (-0.046, -0.058)]
    p.append(cross_plate(scene, "face", face, 0.02, (0, 0.412, z), m["chrome"], 0.004))
    for i in range(5):
        x = -0.04 + i * 0.02
        for sign in (-1, 1):
            fang = [(-0.0078, 0.0), (0.0078, 0.0), (0.0, sign * 0.024)]
            p.append(cross_plate(scene, "fang", fang, 0.012, (x, 0.42, z + sign * 0.058), m["chrome"], 0.0015))
    bolt_row(scene, p, m["gunmetal"], [(sx * 0.049, 0.4235, z + sz * 0.049) for sx in (-1, 1) for sz in (-1, 1)],
             0.0046, along_y())
    p.append(bolt_head(scene, "face_hub", 0.008, 0.006, (0, 0.424, z), along_y(), copper))
    for y in (0.27, 0.345):
        band = [(-0.056, -0.05), (-0.056, 0.05), (-0.05, 0.056), (0.05, 0.056), (0.056, 0.05), (0.056, -0.05),
                (0.05, -0.056), (-0.05, -0.056)]
        p.append(cross_plate(scene, "band", band, 0.014, (0, y, z), m["chassis"], 0.003))
        bolt_row(scene, p, m["chrome"], [(side * 0.0572, y, z) for side in (-1, 1)], 0.0042)

    # perforated ceramic heat shield over the barrels, a ghost ring and a lit front bead
    shield = [(0.238, 0.058), (0.238, 0.066), (0.25, 0.074), (0.39, 0.074), (0.4, 0.066), (0.4, 0.058)]
    p.append(plate(scene, "heat_shield", shield, 0.084, (0, 0, z), m["ceramic"], 0.003))
    for row in (-1, 0, 1):
        for i in range(7):
            p.append(box(scene, "shield_hole", (0.014, 0.011, 0.004), (row * 0.024, 0.262 + i * 0.019, z + 0.0735),
                         material=m["chassis"], bevel=0.0015))
    p.append(pipe(scene, "ghost_ring", ring_points((0.0, 0.153), 0.0085, 0.02, 16), 0.0022, m["chrome"], 6,
                  closed=True))
    p.append(box(scene, "ghost_post", (0.006, 0.006, 0.012), (0, 0.02, 0.14), material=m["chrome"], bevel=0.001))
    p.append(plate(scene, "front_sight", [(0.376, 0.074), (0.394, 0.074), (0.39, 0.09), (0.38, 0.09)], 0.005,
                   (0, 0, z), m["gunmetal"], 0.001))
    p.append(box(scene, "front_bead", (0.003, 0.003, 0.005), (0, 0.384, z + 0.089), material=glow))

    # the slide: a ribbed fore end riding two chrome rods under the barrels
    for side in (-1, 1):
        p.append(pipe(scene, "slide_rod", [(side * 0.02, 0.12, z - 0.062), (side * 0.02, 0.4, z - 0.062)], 0.0048,
                      m["chrome"], 8))
    slide = [(0.236, -0.05), (0.364, -0.05), (0.372, -0.064), (0.36, -0.086), (0.25, -0.086), (0.232, -0.068)]
    p.append(plate(scene, "slide", slide, 0.056, (0, 0, z), m["chassis"], 0.006))
    p[-1]["bone"] = "bolt"
    for i in range(8):
        p.append(box(scene, "slide_rib", (0.06, 0.0055, 0.03), (0, 0.252 + i * 0.0145, z - 0.068),
                     material=m["rubber"], bevel=0.0015))
        p[-1]["bone"] = "bolt"
    p.append(box(scene, "rod_bracket", (0.06, 0.012, 0.024), (0, 0.395, z - 0.06), material=m["gunmetal"],
                 bevel=0.003))

    frame = [(-0.095, 0.006), (-0.095, 0.03), (0.03, 0.03), (0.03, 0.012), (0.0, 0.006)]
    p.append(plate(scene, "frame", frame, 0.05, material=m["gunmetal"], bevel=0.004))
    p.append(box(scene, "safety", (0.056, 0.01, 0.01), (0, -0.07, 0.04), material=copper, bevel=0.002))
    pistol_grip(scene, p, m, (-0.06, 0.012), length=0.11, accent=copper)
    trigger_group(scene, p, m, (-0.034, 0.008), 0.066, 0.033)
    p.append(pipe(scene, "sling_loop", ring_points((0.0, 0.062), 0.009, -0.09, 14), 0.002, m["chrome"], 6,
                  closed=True))
    return p


def the_maw(scene):
    return build(scene, "the_maw", os.path.join("weapons", "the_maw.glb"), the_maw_parts(scene), size=2048,
                 emission_strength=8.0)


def zigzag(start, end, steps, amplitude, seed):
    """A jagged path from `start` to `end`: arcs, with a repeatable wobble."""
    start, end = Vector(start), Vector(end)
    points = []
    for i in range(steps + 1):
        t = i / steps
        point = start.lerp(end, t)
        if 0 < i < steps:
            point += Vector((0.0, math.sin(seed * 12.9898 + i * 4.1) * amplitude,
                             math.cos(seed * 7.233 + i * 2.7) * amplitude))
        points.append(point)
    return points


def storm_tendril_parts(scene):
    """STORM TENDRIL, the beam. Two chrome electrode blades reach forward from a ceramic body on stacked insulators,
    cyan arcs jumping the gap between them, under a glass capacitor wound in copper and crowned by a chrome discharge
    ring. Capacitor and the fins behind it are its heat sink, nothing to reload. Grip at the origin, axis z 0.07,
    blade tips at y 0.55."""
    m = weapon_palette("st")
    copper = surface("st_copper", "#C8703A", 1.0, 0.3, worn="#FFC9A0", brushed=True, grime=0.1)
    glow = surface("st_glow", "#00E5FF", 0.0, 0.25, emission="#22EEFF")
    z = 0.07
    p = []

    body = [(-0.1, 0.03), (-0.1, 0.092), (-0.082, 0.112), (0.12, 0.112), (0.15, 0.098), (0.15, 0.03)]
    p.append(plate(scene, "body", body, 0.068, material=m["ceramic"], bevel=0.006))
    belly = [(-0.085, 0.03), (0.14, 0.03), (0.14, 0.016), (0.09, 0.004), (-0.07, 0.004)]
    p.append(plate(scene, "belly", belly, 0.058, material=m["chassis"], bevel=0.004))
    for side in (-1, 1):
        inset = [(-0.08, 0.044), (-0.08, 0.084), (-0.066, 0.098), (0.1, 0.098), (0.118, 0.084), (0.118, 0.044)]
        p.append(plate(scene, "body_inset", inset, 0.003, (side * 0.035, 0, 0), m["chassis"], 0.0012))
        for i in range(5):
            p.append(lathe(scene, "gauge_cell", [(0.0, 0.0), (0.0, 0.0062), (0.003, 0.0062), (0.004, 0.0048),
                                                 (0.004, 0.0)], (side * 0.0362, -0.052 + i * 0.022, 0.072),
                           glow if i < 4 else m["glass"], 10, rotation=(0, 0, math.radians(-90 * side))))
        p.append(box(scene, "panel_line", (0.002, 0.18, 0.0016), (side * 0.0372, 0.02, 0.052), material=m["chrome"]))
        bolt_row(scene, p, m["chrome"], [(side * 0.0362, y, zz) for y in (-0.07, 0.108) for zz in (0.05, 0.09)],
                 0.0034)

    # emitter block and the two electrode blades on ribbed insulators
    emitter = [(-0.046, -0.036), (-0.046, 0.036), (-0.034, 0.046), (0.034, 0.046), (0.046, 0.036), (0.046, -0.036),
               (0.034, -0.046), (-0.034, -0.046)]
    p.append(cross_plate(scene, "emitter", emitter, 0.05, (0, 0.172, z), m["gunmetal"], 0.004))
    p.append(cylinder(scene, "emitter_eye", 0.016, 0.006, (0, 0.199, z), along_y(), glow, 16))
    p.append(lathe(scene, "emitter_lip", [(0.196, 0.016), (0.196, 0.022), (0.204, 0.02), (0.204, 0.016)], (0, 0, z),
                   m["chrome"], 16, caps=False))
    for side in (-1, 1):
        x = side * 0.031
        for i in range(4):
            y = 0.204 + i * 0.011
            p.append(lathe(scene, "insulator", [(y, 0.008), (y + 0.002, 0.0155 - i * 0.0012),
                                                (y + 0.006, 0.0155 - i * 0.0012), (y + 0.008, 0.008)], (x, 0, z),
                           m["ceramic"], 14, bevel=0.0006))
        blade = [(0.246, -0.02), (0.246, 0.02), (0.43, 0.02), (0.5, 0.012), (0.555, 0.0), (0.5, -0.012),
                 (0.43, -0.02)]
        p.append(plate(scene, "blade", blade, 0.011, (x, 0, z), m["chrome"], 0.002, width_end=0.004))
        for i in range(5):
            p.append(box(scene, "blade_window", (0.013, 0.022, 0.012), (x, 0.275 + i * 0.034, z), material=m["chassis"],
                         bevel=0.002))
        for i in range(9):
            y = 0.262 + i * 0.03
            p.append(plate(scene, "blade_tooth", [(y - 0.006, 0.0), (y + 0.006, 0.0), (y, 0.0085)], 0.004,
                           (x - side * 0.0085, 0, z), copper, 0.0008, rotation=(0, math.radians(-90 * side), 0)))
        p.append(pipe(scene, "blade_feed", [(side * 0.04, 0.12, z + 0.03), (side * 0.046, 0.17, z + 0.03),
                                            (side * 0.044, 0.23, z + 0.018), (side * 0.037, 0.262, z + 0.012)],
                      0.0036, copper, 8))
    for i in range(7):
        y = 0.268 + i * 0.04
        p.append(pipe(scene, "arc", zigzag((-0.024, y, z), (0.024, y + 0.012 * math.sin(i * 1.7), z), 6, 0.0075, i),
                      0.0022, glow, 5))
    p.append(pipe(scene, "arc_tip", zigzag((-0.021, 0.52, z), (0.021, 0.528, z), 5, 0.006, 9), 0.0026, glow, 5))

    # capacitor: a lit glass cell in a chrome cage, wound in copper, finned caps and a discharge ring above
    cz = z + 0.078
    p.append(cylinder(scene, "capacitor", 0.0235, 0.15, (0, 0.03, cz), along_y(), glow, 20))
    p.append(pipe(scene, "capacitor_coil", helix_points((0.0, cz), 0.0262, -0.03, 0.09, 9, 14), 0.0019, copper, 5))

    def cage(a, i):
        return pipe(scene, "cage_bar", [(0.032 * math.cos(a), -0.046, cz + 0.032 * math.sin(a)),
                                        (0.032 * math.cos(a), 0.106, cz + 0.032 * math.sin(a))], 0.0026,
                    m["chrome"], 6)

    p.extend(radial(6, cage, math.radians(30)))
    for y, flip in ((-0.05, -1), (0.11, 1)):
        cap = [(y - flip * 0.004, 0.02), (y, 0.036), (y + flip * 0.012, 0.036), (y + flip * 0.018, 0.028),
               (y + flip * 0.026, 0.028), (y + flip * 0.03, 0.016)]
        p.append(lathe(scene, "capacitor_cap", cap if flip > 0 else list(reversed(cap)), (0, 0, cz), m["gunmetal"],
                       18, bevel=0.001))
        p.append(gear(scene, "cap_crown", 0.0395, 0.036, 14, 0.008, (0, y + flip * 0.006, cz), m["chrome"]))
    p.append(lathe(scene, "terminal", [(0.0, 0.0), (0.0, 0.0085), (0.012, 0.0085), (0.016, 0.0055), (0.03, 0.0055),
                                       (0.034, 0.009), (0.038, 0.0)], (0, 0.03, cz + 0.03), m["chrome"], 12,
                   rotation=(math.radians(90), 0, 0)))
    p.append(torus(scene, "discharge_ring", 0.026, 0.0062, (0, 0.03, cz + 0.066), (0, 0, 0), m["chrome"], 32, 10))
    p.append(sphere(scene, "discharge_ball", 0.0085, (0, 0.03, cz + 0.066), material=glow, subdivisions=2))

    # radiator: tapered fins on a spine behind the capacitor
    for i in range(6):
        y = -0.066 - i * 0.0085
        p.append(cross_plate(scene, "radiator_fin", arch(0.031, 0.094 - i * 0.004, 0.114 - i * 0.006, 0.036), 0.0038,
                             (0, y, 0), m["gunmetal"], 0.0008))
    p.append(box(scene, "radiator_spine", (0.012, 0.06, 0.05), (0, -0.088, 0.064), material=m["chassis"],
                 bevel=0.003))
    p.append(lathe(scene, "ground_lug", [(0.0, 0.0), (0.0, 0.006), (0.01, 0.006), (0.012, 0.0085), (0.016, 0.0085),
                                         (0.016, 0.0)], (0, -0.118, 0.064), copper, 10,
                   rotation=(0, 0, math.radians(180))))

    frame = [(-0.092, 0.006), (-0.092, 0.03), (0.03, 0.03), (0.03, 0.012), (0.0, 0.006)]
    p.append(plate(scene, "frame", frame, 0.048, material=m["gunmetal"], bevel=0.004))
    pistol_grip(scene, p, m, (-0.052, 0.012), length=0.11, depth=0.048, width=0.034, accent=copper)
    trigger_group(scene, p, m, (-0.026, 0.006), 0.064, 0.032)
    side_handle(scene, p, m, (-0.03, 0.18, z - 0.03), 0.08)
    return p


def storm_tendril(scene):
    return build(scene, "storm_tendril", os.path.join("weapons", "storm_tendril.glb"), storm_tendril_parts(scene),
                 size=2048, emission_strength=8.0)


def grave_mortar_parts(scene):
    """GRAVE MORTAR, the grenade launcher and the other weapon that reloads. A six chamber revolving drum, each
    chamber a tube with a brass shell rim and primer showing on the back face, under a ceramic top strap with a
    brass ladder sight; a short ribbed barrel ending in a flared chrome mouth; a ribbed pump on two rods. The
    reload swings the drum (bone "mag") and racks the pump (bone "bolt"). Grip at the origin, axis z 0.08, mouth
    at y 0.42."""
    m = weapon_palette("gm")
    brass = surface("gm_brass", "#C99A3C", 1.0, 0.22, worn="#FFE3A0", brushed=True, grime=0.1)
    oxide = surface("gm_oxide", "#E8742A", 0.65, 0.32, worn="#FFC08A", noise_scale=90.0, grime=0.1)
    glow = surface("gm_glow", "#FF6A1A", 0.0, 0.3, emission="#FF7A2A")
    z = 0.08
    p = []

    # frame: a recoil shield behind the drum, a top strap over it and a yoke in front
    shield = [(-0.11, 0.03), (-0.11, 0.118), (-0.09, 0.142), (0.022, 0.142), (0.022, 0.03)]
    p.append(plate(scene, "recoil_shield", shield, 0.07, material=m["ceramic"], bevel=0.006))
    strap = [(0.012, 0.146), (0.012, 0.166), (0.03, 0.172), (0.22, 0.172), (0.262, 0.15), (0.262, 0.118),
             (0.238, 0.118), (0.238, 0.142), (0.2, 0.154), (0.022, 0.154)]
    p.append(plate(scene, "top_strap", strap, 0.036, material=m["ceramic"], bevel=0.004))
    yoke = [(-0.036, -0.012), (-0.036, 0.052), (-0.022, 0.066), (0.022, 0.066), (0.036, 0.052), (0.036, -0.012),
            (0.022, -0.076), (-0.022, -0.076)]
    p.append(cross_plate(scene, "yoke", yoke, 0.03, (0, 0.196, z), m["gunmetal"], 0.004))
    for side in (-1, 1):
        inset = [(-0.094, 0.046), (-0.094, 0.11), (-0.08, 0.126), (0.008, 0.126), (0.008, 0.046)]
        p.append(plate(scene, "shield_inset", inset, 0.003, (side * 0.036, 0, 0), m["chassis"], 0.0012))
        bolt_row(scene, p, m["chrome"], [(side * 0.0372, y, zz) for y in (-0.082, -0.006) for zz in (0.056, 0.114)],
                 0.0036)
        p.append(box(scene, "panel_line", (0.002, 0.08, 0.0016), (side * 0.0382, -0.044, 0.086), material=brass))
    p.append(box(scene, "latch", (0.014, 0.034, 0.008), (0, -0.05, 0.148), (math.radians(10), 0, 0), brass, 0.002))
    p.append(cylinder(scene, "hinge_pin", 0.0055, 0.05, (0, 0.196, z - 0.07), along_x(), m["chrome"], 10,
                      bevel=0.001))

    # the drum: fluted body, six chambers with shell rims and primers, an index band, a ratchet
    drum = [lathe(scene, "drum", [(0.03, 0.058), (0.036, 0.066), (0.164, 0.066), (0.17, 0.058)], (0, 0, z),
                  m["gunmetal"], 30, bevel=0.0012)]
    drum.append(lathe(scene, "drum_band", [(0.118, 0.0665), (0.121, 0.069), (0.137, 0.069), (0.14, 0.0665)],
                      (0, 0, z), oxide, 30, bevel=0.0008, caps=False))

    def chamber(a, i):
        x, zz = 0.041 * math.cos(a), 0.041 * math.sin(a)
        made = [lathe(scene, "chamber", [(0.024, 0.0185), (0.176, 0.0185), (0.176, 0.0145), (0.03, 0.0145)],
                      (x, 0, z + zz), m["chassis"], 14, caps=False),
                lathe(scene, "shell_rim", [(0.02, 0.0165), (0.024, 0.0172), (0.03, 0.0172), (0.03, 0.0)],
                      (x, 0, z + zz), brass, 14),
                cylinder(scene, "primer", 0.0052, 0.003, (x, 0.0195, z + zz), along_y(), m["chrome"], 10),
                cylinder(scene, "warhead", 0.0138, 0.004, (x, 0.172, z + zz), along_y(), oxide, 14)]
        fx, fz = 0.066 * math.cos(a + math.pi / 6), 0.066 * math.sin(a + math.pi / 6)
        made.append(cylinder(scene, "flute", 0.0105, 0.1, (fx, 0.086, z + fz), along_y(), m["chassis"], 10))
        return made

    drum.extend(radial(6, chamber, math.pi / 6))
    drum.append(gear(scene, "ratchet", 0.022, 0.016, 6, 0.008, (0, 0.026, z), m["chrome"]))
    drum.append(lathe(scene, "axle", [(0.014, 0.0095), (0.184, 0.0095), (0.19, 0.0065), (0.19, 0.0)], (0, 0, z),
                      m["chrome"], 12))
    p.extend(tag_all(drum, "mag"))

    # barrel: ribbed, banded in oxide, ending in a flared mouth with a lit throat
    barrel = [(0.196, 0.034), (0.21, 0.037), (0.228, 0.037), (0.232, 0.033), (0.36, 0.033), (0.366, 0.037),
              (0.378, 0.037), (0.42, 0.054), (0.424, 0.054), (0.424, 0.048), (0.384, 0.029), (0.24, 0.029)]
    p.append(lathe(scene, "barrel", barrel, (0, 0, z), m["chassis"], 24, bevel=0.001))
    p.append(lathe(scene, "mouth", [(0.4, 0.0462), (0.404, 0.0495), (0.42, 0.056), (0.426, 0.056), (0.426, 0.0535)],
                   (0, 0, z), m["chrome"], 24, bevel=0.0008, caps=False))
    p.append(lathe(scene, "band", [(0.244, 0.0335), (0.247, 0.0365), (0.265, 0.0365), (0.268, 0.0335)], (0, 0, z),
                   oxide, 24, bevel=0.0008, caps=False))
    for y in (0.285, 0.305, 0.325, 0.345):
        p.append(lathe(scene, "barrel_rib", [(y, 0.033), (y + 0.002, 0.036), (y + 0.008, 0.036), (y + 0.01, 0.033)],
                       (0, 0, z), m["gunmetal"], 24, caps=False))
    p.append(cylinder(scene, "throat", 0.027, 0.004, (0, 0.38, z), along_y(), glow, 20))

    def land(a, i):
        return box(scene, "rifling", (0.003, 0.04, 0.006), (0.0305 * math.cos(a), 0.4, z + 0.0305 * math.sin(a)),
                   (0, -a, math.radians(12)), m["gunmetal"])

    p.extend(radial(8, land))

    # ladder sight: two brass uprights with rungs, and a lit front post on the strap
    for side in (-1, 1):
        p.append(box(scene, "ladder_side", (0.003, 0.004, 0.058), (side * 0.011, 0.06, 0.2), material=brass,
                     bevel=0.0008))
    for i in range(5):
        p.append(box(scene, "ladder_rung", (0.024, 0.003, 0.0024), (0, 0.06, 0.18 + i * 0.011), material=brass))
    p.append(box(scene, "ladder_foot", (0.03, 0.014, 0.006), (0, 0.06, 0.1745), material=m["gunmetal"],
                 bevel=0.0015))
    p.append(pipe(scene, "front_ring", ring_points((0.0, 0.186), 0.011, 0.25, 16), 0.0026, m["chrome"], 6,
                  closed=True))
    p.append(box(scene, "front_post", (0.003, 0.003, 0.012), (0, 0.25, 0.181), material=glow))

    # pump: a ribbed fore end on two rods, racked by the reload clip
    pump = [plate(scene, "pump", [(0.212, -0.034), (0.33, -0.034), (0.338, -0.046), (0.326, -0.07), (0.224, -0.07),
                                  (0.208, -0.05)], 0.054, (0, 0, z), m["chassis"], 0.006)]
    for i in range(7):
        pump.append(box(scene, "pump_rib", (0.058, 0.0055, 0.03), (0, 0.228 + i * 0.0152, z - 0.052),
                        material=m["rubber"], bevel=0.0015))
    pump.append(box(scene, "pump_yoke", (0.05, 0.012, 0.018), (0, 0.334, z - 0.04), material=brass, bevel=0.003))
    p.extend(tag_all(pump, "bolt"))
    for side in (-1, 1):
        p.append(pipe(scene, "pump_rod", [(side * 0.018, 0.196, z - 0.044), (side * 0.018, 0.39, z - 0.044)], 0.0042,
                      m["chrome"], 8))
    p.append(box(scene, "rod_bracket", (0.052, 0.012, 0.022), (0, 0.388, z - 0.04), material=m["gunmetal"],
                 bevel=0.003))

    frame = [(-0.112, 0.01), (-0.112, 0.034), (0.03, 0.034), (0.03, 0.014), (0.0, 0.008), (-0.02, 0.008)]
    p.append(plate(scene, "lower_frame", frame, 0.05, material=m["gunmetal"], bevel=0.004))
    p.append(plate(scene, "hammer", [(-0.112, 0.118), (-0.134, 0.134), (-0.13, 0.146), (-0.112, 0.14)], 0.012,
                   material=m["chrome"], bevel=0.002))
    pistol_grip(scene, p, m, (-0.07, 0.014), length=0.112, accent=brass)
    trigger_group(scene, p, m, (-0.044, 0.01), 0.07, 0.034)
    p.append(pipe(scene, "sling_loop", ring_points((0.0, 0.07), 0.009, -0.115, 14), 0.002, m["chrome"], 6,
                  closed=True))
    return p


def grave_mortar(scene):
    return build(scene, "grave_mortar", os.path.join("weapons", "grave_mortar.glb"), grave_mortar_parts(scene),
                 size=2048, emission_strength=7.0)


def nova_caster_parts(scene):
    """NOVA CASTER, the plasma gun. A stretched violet plasma cell hangs in an open ceramic frame inside three gold
    containment hoops and a copper winding, rows of gunmetal louvers along both flanks bleed its heat, and a
    stepped chrome nozzle funnels the bolts out through three accelerator rings. Cell and louvers are the heat
    sink, nothing to reload. Grip at the origin, axis z 0.085, muzzle at y 0.48."""
    m = weapon_palette("nc")
    gold = surface("nc_gold", "#E0AE48", 1.0, 0.18, worn="#FFF0B0", brushed=True, grime=0.06)
    copper = surface("nc_copper", "#C8703A", 1.0, 0.3, worn="#FFC9A0", brushed=True, grime=0.1)
    violet = surface("nc_violet", "#A040FF", 0.0, 0.2, emission="#B455FF")
    z = 0.085
    p = []

    body = [(-0.105, 0.04), (-0.105, 0.108), (-0.088, 0.126), (0.03, 0.126), (0.06, 0.112), (0.06, 0.04)]
    p.append(plate(scene, "body", body, 0.064, material=m["chassis"], bevel=0.006))
    hood = [(-0.092, 0.126), (-0.082, 0.136), (0.02, 0.136), (0.036, 0.126)]
    p.append(plate(scene, "hood", hood, 0.05, material=m["ceramic"], bevel=0.004))
    for i in range(6):
        p.append(cross_plate(scene, "hood_fin", arch(0.02, 0.008, 0.014 - abs(i - 2.5) * 0.001), 0.0042,
                             (0, -0.07 + i * 0.017, 0.136), gold, 0.0008))
    for side in (-1, 1):
        inset = [(-0.09, 0.054), (-0.09, 0.1), (-0.078, 0.112), (0.02, 0.112), (0.04, 0.1), (0.04, 0.054)]
        p.append(plate(scene, "body_inset", inset, 0.003, (side * 0.033, 0, 0), m["ceramic"], 0.0012))
        p.append(lathe(scene, "injector", [(0.0, 0.0), (0.0, 0.009), (0.005, 0.009), (0.006, 0.0115), (0.014, 0.0115),
                                           (0.016, 0.008), (0.016, 0.0)], (side * 0.0345, -0.04, 0.084), gold, 14,
                       rotation=(0, 0, math.radians(-90 * side))))
        p.append(box(scene, "status_strip", (0.0024, 0.05, 0.005), (side * 0.0352, 0.004, 0.064), material=violet))
        bolt_row(scene, p, m["chrome"], [(side * 0.0352, y, zz) for y in (-0.08, 0.028) for zz in (0.062, 0.104)],
                 0.0034)

    # open frame: two ceramic rails with a row of angled louvers on each flank
    for side in (-1, 1):
        x = side * 0.049
        rail_outline = [(0.05, -0.03), (0.05, 0.03), (0.07, 0.036), (0.29, 0.036), (0.318, 0.022), (0.318, -0.022),
                        (0.29, -0.036), (0.07, -0.036)]
        p.append(plate(scene, "frame_rail", rail_outline, 0.011, (x, 0, z), m["ceramic"], 0.003))
        for i in range(8):
            p.append(box(scene, "louver", (0.0055, 0.014, 0.05), (side * 0.0585, 0.088 + i * 0.027, z),
                         (0, 0, side * math.radians(24)), m["gunmetal"], 0.0012))
            p.append(box(scene, "louver_gap", (0.004, 0.009, 0.044), (side * 0.0548, 0.1015 + i * 0.027, z),
                         material=m["chassis"]))
        p.append(box(scene, "rail_trim", (0.003, 0.24, 0.004), (side * 0.0552, 0.18, z + 0.031), material=gold,
                     bevel=0.001))
        bolt_row(scene, p, m["chrome"], [(side * 0.0552, y, z + zz) for y in (0.064, 0.3) for zz in (0.0,)], 0.0042)

    # the cell: plasma inside gold hoops, a copper winding and four chrome stays
    p.append(sphere(scene, "chamber", 0.037, (0, 0.17, z), material=violet, subdivisions=3, scale=(1.0, 2.05, 1.0)))
    for i, y in enumerate((0.118, 0.17, 0.222)):
        p.append(torus(scene, "hoop", 0.0405 if i == 1 else 0.0345, 0.0042, (0, y, z), along_y(), gold, 32, 8))
    p.append(pipe(scene, "cell_winding", helix_points((0.0, z), 0.0415, 0.128, 0.212, 5, 16), 0.0017, copper, 5))
    for a in (45, 135, 225, 315):
        cx, cz = 0.043 * math.cos(math.radians(a)), 0.043 * math.sin(math.radians(a))
        p.append(pipe(scene, "cell_stay", [(cx * 0.62, 0.086, z + cz * 0.62), (cx, 0.12, z + cz), (cx, 0.22, z + cz),
                                           (cx * 0.62, 0.254, z + cz * 0.62)], 0.0024, m["chrome"], 6))
    for y, flip in ((0.084, -1), (0.256, 1)):
        cap = [(y - flip * 0.012, 0.03), (y - flip * 0.006, 0.034), (y + flip * 0.008, 0.034), (y + flip * 0.012,
                                                                                               0.026)]
        p.append(lathe(scene, "chamber_cap", cap if flip > 0 else list(reversed(cap)), (0, 0, z), m["chrome"], 20,
                       bevel=0.001))
        p.append(gear(scene, "cap_knurl", 0.0362, 0.0338, 16, 0.006, (0, y, z), m["gunmetal"]))
    for side in (-1, 1):
        p.append(pipe(scene, "plasma_feed", [(side * 0.022, 0.058, z + 0.03), (side * 0.03, 0.074, z + 0.04),
                                             (side * 0.024, 0.092, z + 0.034)], 0.0034, violet, 8))

    # nozzle, barrel and three accelerator rings stepping down to the muzzle
    nozzle = [(0.262, 0.026), (0.272, 0.03), (0.3, 0.03), (0.33, 0.041), (0.338, 0.041), (0.338, 0.034),
              (0.31, 0.022)]
    p.append(lathe(scene, "nozzle", nozzle, (0, 0, z), m["chrome"], 24, bevel=0.001, caps=False))
    p.append(cylinder(scene, "nozzle_glow", 0.021, 0.004, (0, 0.314, z), along_y(), violet, 18))
    barrel = [(0.31, 0.0195), (0.455, 0.0195), (0.46, 0.0225), (0.48, 0.0225), (0.48, 0.0145), (0.32, 0.0145)]
    p.append(lathe(scene, "barrel", barrel, (0, 0, z), m["chassis"], 18, bevel=0.0008))
    p.append(cylinder(scene, "bore_glow", 0.0125, 0.004, (0, 0.462, z), along_y(), violet, 14))
    for i, y in enumerate((0.365, 0.405, 0.445)):
        r = 0.034 - i * 0.004
        p.append(torus(scene, "accelerator", r, 0.0052, (0, y, z), along_y(), gold if i != 1 else m["chrome"], 28, 8))
        for a in (90, 210, 330):
            ax, az = math.cos(math.radians(a)), math.sin(math.radians(a))
            p.append(pipe(scene, "accelerator_strut", [(0.0195 * ax, y, z + 0.0195 * az), (r * ax, y, z + r * az)],
                          0.0022, m["gunmetal"], 6))
    for a in (90, 210, 330):
        ax, az = math.cos(math.radians(a)), math.sin(math.radians(a))
        p.append(plate(scene, "muzzle_prong", [(0.455, 0.0), (0.455, 0.011), (0.492, 0.004), (0.492, 0.0)], 0.006,
                       (0.0225 * ax, 0, z + 0.0225 * az), m["chrome"], 0.001,
                       rotation=(0, math.radians(90) - math.radians(a), 0)))

    frame = [(-0.1, 0.012), (-0.1, 0.04), (0.04, 0.04), (0.04, 0.02), (0.0, 0.01), (-0.02, 0.01)]
    p.append(plate(scene, "lower_frame", frame, 0.048, material=m["gunmetal"], bevel=0.004))
    pistol_grip(scene, p, m, (-0.06, 0.016), length=0.112, depth=0.048, width=0.034, accent=gold)
    trigger_group(scene, p, m, (-0.034, 0.012), 0.066, 0.033)
    side_handle(scene, p, m, (-0.05, 0.14, z - 0.004), 0.08)
    return p


def nova_caster(scene):
    return build(scene, "nova_caster", os.path.join("weapons", "nova_caster.glb"), nova_caster_parts(scene),
                 size=2048, emission_strength=8.0)


def health_relic(scene):
    cage = surface("hr_cage", "#2D323C", 0.75, 0.4, worn="#7A8494", noise_scale=80.0)
    core = surface("hr_core", "#FF1E38", 0.0, 0.2, emission="#FF1E38")

    p = []
    # 0.36 m tall reliquary centred on the origin
    p.append(sphere(scene, "core", 0.085, (0, 0, 0), material=core, subdivisions=3))
    p.append(cylinder(scene, "cap_top", 0.11, 0.035, (0, 0, 0.16), material=cage, segments=8, bevel=0.006))
    p.append(cylinder(scene, "cap_bottom", 0.11, 0.035, (0, 0, -0.16), material=cage, segments=8, bevel=0.006))
    p.append(crystal(scene, "spire_top", 0.03, 0.08, (0, 0, 0.21), material=cage))
    for k in range(6):
        a = 2.0 * math.pi * k / 6
        p.append(box(scene, f"bar_{k}", (0.016, 0.016, 0.30), (0.105 * math.cos(a), 0.105 * math.sin(a), 0),
                     (0, 0, a), cage, 0.003))
    p.append(torus(scene, "band", 0.11, 0.008, (0, 0, 0), material=cage, segments=32, sides=8))
    p.append(box(scene, "cross_h", (0.12, 0.018, 0.035), (0, -0.095, 0), material=core))
    p.append(box(scene, "cross_v", (0.035, 0.018, 0.12), (0, -0.095, 0), material=core))
    return build(scene, "health_relic", os.path.join("pickups", "health_relic.glb"), p, size=512,
                 emission_strength=7.0)


def armor_plate(scene):
    steel = surface("ap_steel", "#8A94A6", 0.85, 0.32, worn="#D0D6E0", brushed=True)
    bronze = surface("ap_bronze", "#B8860B", 0.9, 0.35, worn="#E8C060", grime=0.3)
    core = surface("ap_core", "#FF8C00", 0.0, 0.25, emission="#FF8C00")

    p = []
    # a cuirass facing -Y (toward the viewer of a pickup spinning around Z), 0.42 m tall
    p.append(box(scene, "chest", (0.30, 0.06, 0.26), (0, 0, 0.03), material=steel, bevel=0.03))
    p.append(box(scene, "abdomen", (0.24, 0.05, 0.08), (0, 0.005, -0.14), material=bronze, bevel=0.015))
    p.append(box(scene, "belt", (0.22, 0.045, 0.05), (0, 0.008, -0.21), material=bronze, bevel=0.012))
    for x in (-0.19, 0.19):
        p.append(box(scene, "pauldron", (0.11, 0.09, 0.07), (x, 0.01, 0.15), (0, math.radians(-x * 80), 0), bronze,
                     0.02))
    p.append(box(scene, "collar", (0.18, 0.07, 0.035), (0, 0.0, 0.18), material=bronze, bevel=0.01))
    p.append(crystal(scene, "core", 0.045, 0.11, (0, -0.04, 0.04), (math.radians(90), 0, 0), core))
    p.append(torus(scene, "core_rim", 0.055, 0.008, (0, -0.032, 0.04), (math.radians(90), 0, 0), bronze, 28, 8))
    p.append(box(scene, "rib_l", (0.06, 0.012, 0.012), (-0.09, -0.032, -0.02), (0, 0, 0), core))
    p.append(box(scene, "rib_r", (0.06, 0.012, 0.012), (0.09, -0.032, -0.02), (0, 0, 0), core))
    return build(scene, "armor_plate", os.path.join("pickups", "armor_plate.glb"), p, size=512,
                 emission_strength=6.0)


def stone_module(scene, name, carve, roughness=0.65):
    """A 2 x 2 m slab whose top face carries one tile of the pattern on a 0..1 uv, so the baked set tiles."""
    material = surface(f"{name}_stone", "#323844", 0.0, roughness, worn="#59606E", noise_scale=6.0, carve=carve,
                       uv_space=True, bump=0.35, grime=0.3)
    bm = bmesh.new()
    bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=1.0)
    uv_layer = bm.loops.layers.uv.new("UVMap")
    for face in bm.faces:
        for loop in face.loops:
            loop[uv_layer].uv = ((loop.vert.co.x + 1.0) * 0.5, (loop.vert.co.y + 1.0) * 0.5)
    obj = make_object(scene, name, bm)
    obj.data.materials.append(material)
    bake_asset(obj, 1024, 0.0)
    export(obj, os.path.join("environment", f"{name}.glb"))
    return obj


# ---------------------------------------------------------------------------------------------------------------------
# first-person viewmodels: the weapon plus both arms on one armature, with idle / fire / reload clips
#
# Bones, all in the weapon's frame (origin = the world model's origin, +Y forward, +Z up):
#   root            everything; the fire and idle clips move it so arms and weapon kick together
#     weapon        the weapon mesh; reload tilts it
#       bolt, mag   moving weapon parts (repeater only)
#       ik.R, ik.L  hand targets riding on the weapon (not exported)
#     upper.X > fore.X > hand.X   the arms, solved by IK toward ik.X
#     pole.X        elbow hints (not exported)

FPS = 60
# where the eye sits in the weapon frame; ViewmodelController uses the same hip offset, mirrored into engine axes
VIEWMODEL_EYE = Vector((-0.14, -0.30, 0.17))


def segment_rotation(direction, up_hint=Vector((0, 0, 1))):
    forward = direction.normalized()
    side = forward.cross(up_hint)
    if side.length < 1e-4:
        side = forward.cross(Vector((1, 0, 0)))
    side.normalize()
    up = side.cross(forward)
    # local X across, local Y up, local Z along the segment
    return Matrix((side, up, forward)).transposed().to_euler()


def segment(scene, name, start, end, radius, material, radius_end=None, segments=8, bevel=0.0):
    start, end = Vector(start), Vector(end)
    middle = (start + end) * 0.5
    return cylinder(scene, name, radius, (end - start).length, middle, segment_rotation(end - start), material,
                    segments, radius_top=radius_end, bevel=bevel)


def oriented_box(scene, name, size, center, forward, material, bevel=0.0):
    return box(scene, name, size, center, segment_rotation(Vector(forward)), material, bevel)


def elbow_position(shoulder, wrist, side):
    s = 1.0 if side == "R" else -1.0
    middle = (shoulder + wrist) * 0.5
    return middle + Vector((0.6 * s, 0.0, -1.0)).normalized() * 0.12


def tag(obj, bone):
    obj["bone"] = bone
    return obj


def arm_parts(scene, side, shoulder, wrist, hand_tip, mats):
    """A chunky gauntlet arm from `shoulder` to `wrist` with a fist reaching toward `hand_tip`."""
    plate, sleeve, rune = mats
    s = 1.0 if side == "R" else -1.0
    e = elbow_position(shoulder, wrist, side)
    forearm = wrist - e
    hand = hand_tip - wrist
    upper, fore, palm = f"upper.{side}", f"fore.{side}", f"hand.{side}"
    p = [
        tag(segment(scene, f"sleeve.{side}", shoulder, e, 0.068, sleeve, 0.062, 10), upper),
        tag(sphere(scene, f"elbow_pad.{side}", 0.066, e, material=plate, subdivisions=2, smooth=False), fore),
        tag(segment(scene, f"gauntlet.{side}", e, wrist, 0.064, plate, 0.052, 8, bevel=0.004), fore),
        tag(segment(scene, f"cuff.{side}", wrist - forearm.normalized() * 0.035, wrist, 0.06, sleeve, 0.06, 8,
                    bevel=0.004), fore),
        tag(oriented_box(scene, f"rune.{side}", (0.008, 0.012, forearm.length * 0.55),
                         e + forearm * 0.5 + Vector((0.06 * s, 0, 0.0)), forearm, rune), fore),
        tag(oriented_box(scene, f"palm.{side}", (0.088, 0.052, hand.length * 0.8), wrist + hand * 0.45, hand, plate,
                         0.012), palm),
        tag(oriented_box(scene, f"fingers.{side}", (0.084, 0.046, 0.046), wrist + hand * 0.95 + Vector((0, 0, -0.022)),
                         hand, plate, 0.01), palm),
        tag(oriented_box(scene, f"thumb.{side}", (0.03, 0.03, 0.062), wrist + hand * 0.7 + Vector((-0.042 * s, 0, 0.026)),
                         hand, plate, 0.008), palm),
        tag(oriented_box(scene, f"knuckle_guard.{side}", (0.09, 0.016, 0.05), wrist + hand * 0.8 + Vector((0, 0, 0.032)),
                         hand, sleeve, 0.006), palm),
    ]
    # layered obsidian plates along the top of the forearm
    for i, t in enumerate((0.25, 0.5, 0.75)):
        center = e + forearm * t + Vector((0, 0, 0.054 - 0.006 * i))
        p.append(tag(oriented_box(scene, f"plate_{i}.{side}", (0.088 - 0.008 * i, 0.03, 0.09), center, forearm, plate,
                                  0.008), fore))
    return p, e


def arm_materials():
    plate = surface("arm_plate", "#2A303C", 0.35, 0.5, worn="#5E6878", noise_scale=70.0, bevel_radius=0.006)
    sleeve = surface("arm_sleeve", "#1E222B", 0.0, 0.75, worn="#3A404C", noise_scale=160.0, grime=0.35)
    rune = surface("arm_rune", "#8C3CFF", 0.0, 0.3, emission="#8C3CFF")
    return plate, sleeve, rune


def add_bone(arm, name, head, tail, parent=None, deform=True, connect=False):
    bone = arm.edit_bones.new(name)
    bone.head = Vector(head)
    bone.tail = Vector(tail)
    bone.roll = 0.0
    bone.use_deform = deform
    if parent is not None:
        bone.parent = arm.edit_bones[parent]
        bone.use_connect = connect
    return bone


def build_rig(scene, name, spec):
    data = bpy.data.armatures.new(f"{name}_rig")
    rig = bpy.data.objects.new(f"{name}_rig", data)
    scene.collection.objects.link(rig)
    make_active(rig)
    with override():
        bpy.ops.object.mode_set(mode="EDIT")
    up = Vector((0, 0.05, 0))
    add_bone(data, "root", (0, 0, 0), up)
    add_bone(data, "weapon", (0, 0, 0), up, "root")
    for moving, at in spec["moving"].items():
        add_bone(data, moving, at, Vector(at) + up, "weapon")
    for side in ("R", "L"):
        shoulder, wrist, tip, elbow_at = (Vector(spec[f"{k}.{side}"]) for k in ("shoulder", "wrist", "tip", "elbow"))
        add_bone(data, f"upper.{side}", shoulder, elbow_at, "root")
        add_bone(data, f"fore.{side}", elbow_at, wrist, f"upper.{side}", connect=True)
        add_bone(data, f"hand.{side}", wrist, tip, f"fore.{side}", connect=True)
        add_bone(data, f"ik.{side}", wrist, tip, "weapon", deform=False)
        s = 1.0 if side == "R" else -1.0
        pole = elbow_at + Vector((0.25 * s, 0.0, -0.3))
        add_bone(data, f"pole.{side}", pole, pole + up, "root", deform=False)
    with override():
        bpy.ops.object.mode_set(mode="POSE")

    for side in ("R", "L"):
        fore = rig.pose.bones[f"fore.{side}"]
        ik = fore.constraints.new("IK")
        ik.target = rig
        ik.subtarget = f"ik.{side}"
        ik.pole_target = rig
        ik.pole_subtarget = f"pole.{side}"
        ik.pole_angle = math.radians(-90.0)
        ik.chain_count = 2
        copy = rig.pose.bones[f"hand.{side}"].constraints.new("COPY_ROTATION")
        copy.target = rig
        copy.subtarget = f"ik.{side}"

    with override():
        bpy.ops.object.mode_set(mode="OBJECT")
    return rig


def bind(mesh_obj, rig):
    mesh_obj.parent = rig
    modifier = mesh_obj.modifiers.new("armature", "ARMATURE")
    modifier.object = rig


def key(rig, frame, bone_name, location=(0, 0, 0), rotation=(0, 0, 0)):
    """Keys `bone_name` at `frame`. `location` and `rotation` (xyz euler, radians) are offsets in the parent's axes,
    converted into the bone's own rest frame so every clip is written in weapon space."""
    pose_bone = rig.pose.bones[bone_name]
    bone = pose_bone.bone
    rest = bone.matrix_local if bone.parent is None else bone.parent.matrix_local.inverted() @ bone.matrix_local
    basis = rest.to_3x3()
    inverse = basis.inverted()
    pose_bone.rotation_mode = "QUATERNION"
    pose_bone.location = inverse @ Vector(location)
    pose_bone.rotation_quaternion = (inverse @ Euler(rotation).to_matrix() @ basis).to_quaternion()
    pose_bone.keyframe_insert("location", frame=frame)
    pose_bone.keyframe_insert("rotation_quaternion", frame=frame)


def new_action(rig, name):
    old = bpy.data.actions.get(name)
    if old is not None:
        bpy.data.actions.remove(old)
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    if rig.animation_data is None:
        rig.animation_data_create()
    rig.animation_data.action = action
    for pose_bone in rig.pose.bones:
        pose_bone.location = (0, 0, 0)
        pose_bone.rotation_mode = "QUATERNION"
        pose_bone.rotation_quaternion = (1, 0, 0, 0)
    return action


def idle_clip(rig):
    action = new_action(rig, "idle")
    # two seconds of breathing: a slow rise and a slower sideways drift that meet again at the loop point
    for frame in range(1, 2 * FPS + 2, 10):
        t = (frame - 1) / (2 * FPS) * 2 * math.pi
        key(rig, frame, "root", (0.0012 * math.sin(t * 0.5), 0.0, 0.0018 * math.sin(t)),
            (math.radians(0.5) * math.sin(t + 0.6), 0.0, math.radians(0.3) * math.sin(t * 0.5)))
    return action


def fire_clip(rig, spec):
    action = new_action(rig, "fire")
    kick = spec.get("kick", 1.0)
    # a sharp shove back and up, an overshoot forward, then settle: about 0.2 s
    for frame, back, pitch in ((1, 0.0, 0.0), (3, -0.038, 5.0), (7, 0.006, -0.8), (10, -0.002, 0.3), (13, 0.0, 0.0)):
        key(rig, frame, "root", (0.0, back * kick, 0.004 * kick * pitch / 5.0), (math.radians(pitch * kick), 0, 0))
    if "bolt" in spec["moving"]:
        for frame, y in ((1, 0.0), (3, -0.035), (7, 0.0), (13, 0.0)):
            key(rig, frame, "bolt", (0, y, 0))
    return action


def reload_clip(rig, spec):
    """1.1 s: the weapon rolls toward the left hand, the hand strips the core down, slams it home and racks the
    bolt, then everything settles back to the hip pose."""
    action = new_action(rig, "reload")

    def f(seconds):
        return 1 + round(seconds * FPS)

    tilt = (math.radians(8), math.radians(-24), math.radians(-6))
    for seconds, location, rotation in ((0.0, (0, 0, 0), (0, 0, 0)), (0.15, (0.02, -0.01, -0.03), tilt),
                                        (0.85, (0.02, -0.01, -0.03), tilt), (1.05, (0, 0, 0), (0, 0, 0)),
                                        (1.1, (0, 0, 0), (0, 0, 0))):
        key(rig, f(seconds), "weapon", location, rotation)

    dropped = Vector((0.0, -0.01, -0.09))
    for seconds, location in ((0.0, (0, 0, 0)), (0.25, (0, 0, 0)), (0.38, dropped), (0.5, dropped),
                              (0.58, (0, 0, 0.004)), (0.62, (0, 0, 0)), (1.1, (0, 0, 0))):
        key(rig, f(seconds), "mag", location)

    for seconds, y in ((0.0, 0.0), (0.72, 0.0), (0.8, -0.055), (0.86, 0.0), (1.1, 0.0)):
        key(rig, f(seconds), "bolt", (0, y, 0))

    wrist = Vector(spec["wrist.L"])
    grab = Vector(spec["moving"]["mag"]) - wrist + Vector((0, -0.06, -0.08))
    to_bolt = Vector(spec["moving"]["bolt"]) - wrist + Vector((-0.025, -0.07, 0.005))
    hand_track = (
        (0.0, Vector()),
        (0.18, grab * 0.6),
        (0.25, grab),
        (0.38, grab + dropped),
        (0.5, grab + dropped),
        (0.58, grab + Vector((0, 0, 0.004))),
        (0.66, to_bolt * 0.7),
        (0.72, to_bolt),
        (0.8, to_bolt + Vector((0, -0.055, 0))),
        (0.86, to_bolt),
        (1.0, Vector()),
        (1.1, Vector()),
    )
    for seconds, location in hand_track:
        key(rig, f(seconds), "ik.L", tuple(location))
    return action


def viewmodel(scene, name, parts_fn, spec, clips, emission_strength):
    for action in list(bpy.data.actions):
        bpy.data.actions.remove(action)
    weapon = join(scene, f"{name}_weapon", parts_fn(scene), default_bone="weapon")
    uv_unwrap(weapon, 0.015)
    bake_asset(weapon, 2048, emission_strength)

    mats = arm_materials()
    all_arm_parts = []
    for side in ("R", "L"):
        parts, elbow_at = arm_parts(scene, side, Vector(spec[f"shoulder.{side}"]), Vector(spec[f"wrist.{side}"]),
                                    Vector(spec[f"tip.{side}"]), mats)
        spec[f"elbow.{side}"] = elbow_at
        all_arm_parts.extend(parts)
    arms = join(scene, f"{name}_arms", all_arm_parts, default_bone="root")
    uv_unwrap(arms, 0.01)
    bake_asset(arms, 1024, 2.5)

    rig = build_rig(scene, name, spec)
    bind(weapon, rig)
    bind(arms, rig)

    scene.render.fps = FPS
    actions = [idle_clip(rig)]
    if "fire" in clips:
        actions.append(fire_clip(rig, spec))
    if "reload" in clips:
        actions.append(reload_clip(rig, spec))
    rig.animation_data.action = actions[0]
    scene.frame_set(1)

    path = os.path.join(OUTPUT_DIR, "viewmodels", f"{name}.glb")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    win = window()
    view_layer = win.view_layer if win is not None else bpy.context.view_layer
    for obj in scene.objects:
        obj.select_set(obj in (rig, weapon, arms), view_layer=view_layer)
    view_layer.objects.active = rig
    with override():
        bpy.ops.export_scene.gltf(
            filepath=path, export_format="GLB", use_selection=True, export_apply=False, export_yup=True,
            export_materials="EXPORT", export_image_format="AUTO", export_texcoords=True, export_normals=True,
            export_tangents=True, export_cameras=False, export_lights=False, export_skins=True,
            export_def_bones=True, export_animations=True, export_animation_mode="ACTIONS",
            export_force_sampling=True, export_frame_step=1, export_anim_single_armature=True,
            export_optimize_animation_size=False, export_reset_pose_bones=True,
        )
    print(f"exported {path}")

    # the exporter writes every action in the file, so none may outlive its viewmodel
    rig.animation_data.action = None
    for action in actions:
        bpy.data.actions.remove(action)
    return rig, weapon, arms


# where the eye sits in each weapon's frame. The game's ViewmodelController places each root at the matching hip
# offset: offset = (-eye.x, -eye.z, eye.y) in camera space
VIEWMODEL_EYES = {
    "vm_void_repeater": Vector((-0.14, -0.30, 0.17)),
    "vm_abyssal_launcher": Vector((-0.16, -0.40, 0.23)),
    "vm_singularity_needle": Vector((-0.14, -0.36, 0.19)),
    "vm_the_maw": Vector((-0.15, -0.38, 0.23)),
    "vm_storm_tendril": Vector((-0.15, -0.38, 0.21)),
    "vm_grave_mortar": Vector((-0.16, -0.38, 0.23)),
    "vm_nova_caster": Vector((-0.15, -0.36, 0.21)),
}

RIGHT_HAND = {
    "shoulder.R": (0.12, -0.66, -0.22), "wrist.R": (0.02, -0.16, -0.06), "tip.R": (0.0, -0.08, -0.02),
}


def void_repeater_viewmodel(scene):
    spec = {
        "moving": {"bolt": (-0.036, 0.02, 0.03), "mag": (0.0, 0.06, -0.075)},
        "shoulder.R": (0.10, -0.62, -0.24), "wrist.R": (0.02, -0.11, -0.10), "tip.R": (0.0, -0.03, -0.06),
        "shoulder.L": (-0.36, -0.42, -0.26), "wrist.L": (-0.075, 0.15, -0.035), "tip.L": (-0.03, 0.24, -0.02),
        "kick": 1.0,
    }
    return viewmodel(scene, "vm_void_repeater", void_repeater_parts, spec, ("fire", "reload"), 7.0)


def abyssal_launcher_viewmodel(scene):
    spec = {
        "moving": {}, **RIGHT_HAND,
        "shoulder.L": (-0.40, -0.34, -0.26), "wrist.L": (-0.12, 0.13, 0.0), "tip.L": (-0.085, 0.21, 0.035),
        "kick": 1.6,
    }
    return viewmodel(scene, "vm_abyssal_launcher", abyssal_launcher_parts, spec, ("fire",), 8.0)


def singularity_needle_viewmodel(scene):
    spec = {
        "moving": {}, **RIGHT_HAND,
        "shoulder.L": (-0.36, -0.40, -0.22), "wrist.L": (-0.06, 0.01, 0.0), "tip.L": (-0.015, 0.085, 0.03),
        "kick": 1.3,
    }
    return viewmodel(scene, "vm_singularity_needle", singularity_needle_parts, spec, ("fire",), 8.0)


def the_maw_viewmodel(scene):
    spec = {
        "moving": {}, **RIGHT_HAND,
        "shoulder.L": (-0.38, -0.30, -0.28), "wrist.L": (-0.07, 0.22, -0.03), "tip.L": (-0.02, 0.3, -0.008),
        "kick": 2.0,
    }
    return viewmodel(scene, "vm_the_maw", the_maw_parts, spec, ("fire",), 8.0)


def storm_tendril_viewmodel(scene):
    spec = {
        "moving": {}, **RIGHT_HAND,
        "shoulder.L": (-0.38, -0.36, -0.26), "wrist.L": (-0.095, 0.11, -0.03), "tip.L": (-0.058, 0.185, 0.0),
        "kick": 0.4,
    }
    return viewmodel(scene, "vm_storm_tendril", storm_tendril_parts, spec, ("fire",), 8.0)


def grave_mortar_viewmodel(scene):
    spec = {
        "moving": {"mag": (0.0, 0.1, 0.08), "bolt": (0.0, 0.27, 0.028)}, **RIGHT_HAND,
        "shoulder.L": (-0.38, -0.32, -0.28), "wrist.L": (-0.07, 0.2, -0.02), "tip.L": (-0.02, 0.28, 0.005),
        "kick": 1.7,
    }
    return viewmodel(scene, "vm_grave_mortar", grave_mortar_parts, spec, ("fire", "reload"), 7.0)


def nova_caster_viewmodel(scene):
    spec = {
        "moving": {}, **RIGHT_HAND,
        "shoulder.L": (-0.38, -0.36, -0.26), "wrist.L": (-0.1, 0.1, 0.0), "tip.L": (-0.062, 0.18, 0.03),
        "kick": 0.35,
    }
    return viewmodel(scene, "vm_nova_caster", nova_caster_parts, spec, ("fire",), 8.0)


def eye_camera(scene, eye=VIEWMODEL_EYE):
    """A camera where the player's eye sits relative to the weapon, with the game's vertical field of view."""
    camera = bpy.data.objects.get("viewmodel_eye")
    if camera is None:
        camera = bpy.data.objects.new("viewmodel_eye", bpy.data.cameras.new("viewmodel_eye"))
    if camera.name not in scene.objects:
        scene.collection.objects.link(camera)
    camera.data.sensor_fit = "VERTICAL"
    camera.data.angle = math.radians(78.0)
    camera.data.clip_start = 0.02
    camera.location = eye
    camera.rotation_euler = (math.radians(90.0), 0.0, math.radians(-2.9))
    scene.camera = camera
    return camera


def main():
    scene = fresh_scene()
    made = [
        void_repeater(scene),
        abyssal_launcher(scene),
        singularity_needle(scene),
        the_maw(scene),
        storm_tendril(scene),
        grave_mortar(scene),
        nova_caster(scene),
        health_relic(scene),
        armor_plate(scene),
        stone_module(scene, "obsidian_floor_tile", "tiles", 0.6),
        stone_module(scene, "carved_wall_module", "ashlar", 0.7),
    ]
    void_repeater_viewmodel(scene)
    abyssal_launcher_viewmodel(scene)
    singularity_needle_viewmodel(scene)
    the_maw_viewmodel(scene)
    storm_tendril_viewmodel(scene)
    grave_mortar_viewmodel(scene)
    nova_caster_viewmodel(scene)
    # spread them out so the scene reads as a lineup in the viewport
    for i, obj in enumerate(made):
        obj.location.x += i * 0.9 if i < 9 else 0.0
        if i >= 9:
            obj.location = (2.0 + (i - 9) * 2.2, 2.5, 0.0)
    print("generated", len(made), "assets into", OUTPUT_DIR)


if __name__ == "__main__":
    main()

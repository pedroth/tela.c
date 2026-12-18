#include "../src/index.c"
#include <ctype.h>

/* =============================================================================
 * Constants
 * ========================================================================== */

static const char* GLTF_FILE = "assets/glass_of_water.gltf";
static const char* GLTF_BASE_DIR = "assets/";

static const u32 WIDTH = 800 / 2;
static const u32 HEIGHT = 640 / 2;

// Path depth. Nested dielectrics need many hits: in glass_of_water.gltf a ray
// crosses glass (2) + water (2) + glass (2) before reaching the backdrop, so 5
// bounces leaves the glass black. (pbrt used max_depth 33 for that scene.)
static const u32 BOUNCES = 12;

// Fallback lighting, used only when the glTF has no emissive materials
// (e.g. living_room_core.gltf):
//   - the translucent wall sconce shades (made emissive),
//   - an extra rectangular ceiling panel light, and
//   - a bright daylight sky seen through the windows.
static const Color SCONCE_EMISSION = { 6.0f, 4.8f, 3.2f, 1.0f };
static const Color CEILING_EMISSION = { 2.5f, 2.4f, 2.2f, 1.0f };

/* =============================================================================
 * Minimal JSON parser
 * ========================================================================== */

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct Json {
  JsonType type;
  f64 number;
  bool boolean;
  char* string;
  struct Json* items;  // array elements or object values
  char** keys;         // object keys (NULL for arrays)
  u32 count;
} Json;

typedef struct {
  const char* p;
  bool error;
} JsonParser;

static void json_skip_ws(JsonParser* jp) {
  while (*jp->p && isspace((unsigned char)*jp->p)) jp->p++;
}

static Json json_parse_value(JsonParser* jp);

static char* json_parse_raw_string(JsonParser* jp) {
  // assumes *jp->p == '"'
  jp->p++;
  u32 cap = 16, len = 0;
  char* out = (char*)malloc(cap);
  while (*jp->p && *jp->p != '"') {
    char c = *jp->p++;
    if (c == '\\') {
      char e = *jp->p++;
      switch (e) {
        case 'n': c = '\n'; break;
        case 't': c = '\t'; break;
        case 'r': c = '\r'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'u':
          // non-ASCII escapes are irrelevant here: keep a placeholder
          for (u32 i = 0; i < 4 && *jp->p; i++) jp->p++;
          c = '?';
          break;
        default: c = e; break;  // \" \\ \/
      }
    }
    if (len + 1 >= cap) {
      cap *= 2;
      out = (char*)realloc(out, cap);
    }
    out[len++] = c;
  }
  if (*jp->p == '"')
    jp->p++;
  else
    jp->error = true;
  out[len] = '\0';
  return out;
}

static void json_push(Json* container, Json value, char* key, u32* cap) {
  if (container->count >= *cap) {
    *cap = *cap ? *cap * 2 : 4;
    container->items = (Json*)realloc(container->items, *cap * sizeof(Json));
    if (container->type == JSON_OBJECT)
      container->keys = (char**)realloc(container->keys, *cap * sizeof(char*));
  }
  container->items[container->count] = value;
  if (container->type == JSON_OBJECT)
    container->keys[container->count] = key;
  container->count++;
}

static Json json_parse_value(JsonParser* jp) {
  Json v = { 0 };
  json_skip_ws(jp);
  char c = *jp->p;
  if (c == '{') {
    v.type = JSON_OBJECT;
    u32 cap = 0;
    jp->p++;
    json_skip_ws(jp);
    if (*jp->p == '}') {
      jp->p++;
      return v;
    }
    while (!jp->error) {
      json_skip_ws(jp);
      if (*jp->p != '"') {
        jp->error = true;
        break;
      }
      char* key = json_parse_raw_string(jp);
      json_skip_ws(jp);
      if (*jp->p != ':') {
        jp->error = true;
        free(key);
        break;
      }
      jp->p++;
      Json item = json_parse_value(jp);
      json_push(&v, item, key, &cap);
      json_skip_ws(jp);
      if (*jp->p == ',') {
        jp->p++;
      } else if (*jp->p == '}') {
        jp->p++;
        break;
      } else {
        jp->error = true;
      }
    }
  } else if (c == '[') {
    v.type = JSON_ARRAY;
    u32 cap = 0;
    jp->p++;
    json_skip_ws(jp);
    if (*jp->p == ']') {
      jp->p++;
      return v;
    }
    while (!jp->error) {
      Json item = json_parse_value(jp);
      json_push(&v, item, NULL, &cap);
      json_skip_ws(jp);
      if (*jp->p == ',') {
        jp->p++;
      } else if (*jp->p == ']') {
        jp->p++;
        break;
      } else {
        jp->error = true;
      }
    }
  } else if (c == '"') {
    v.type = JSON_STRING;
    v.string = json_parse_raw_string(jp);
  } else if (strncmp(jp->p, "true", 4) == 0) {
    v.type = JSON_BOOL;
    v.boolean = true;
    jp->p += 4;
  } else if (strncmp(jp->p, "false", 5) == 0) {
    v.type = JSON_BOOL;
    jp->p += 5;
  } else if (strncmp(jp->p, "null", 4) == 0) {
    v.type = JSON_NULL;
    jp->p += 4;
  } else {
    char* end = NULL;
    v.type = JSON_NUMBER;
    v.number = strtod(jp->p, &end);
    if (end == jp->p)
      jp->error = true;
    else
      jp->p = end;
  }
  return v;
}

static void json_free(Json* v) {
  if (v->type == JSON_STRING) free(v->string);
  for (u32 i = 0; i < v->count; i++) {
    json_free(&v->items[i]);
    if (v->keys) free(v->keys[i]);
  }
  free(v->items);
  free(v->keys);
}

static const Json* json_get(const Json* obj, const char* key) {
  if (!obj || obj->type != JSON_OBJECT) return NULL;
  for (u32 i = 0; i < obj->count; i++)
    if (strcmp(obj->keys[i], key) == 0) return &obj->items[i];
  return NULL;
}

static const Json* json_at(const Json* arr, u32 i) {
  if (!arr || arr->type != JSON_ARRAY || i >= arr->count) return NULL;
  return &arr->items[i];
}

static u32 json_len(const Json* arr) {
  return (arr && arr->type == JSON_ARRAY) ? arr->count : 0;
}

static f64 json_num(const Json* v, f64 fallback) {
  return (v && v->type == JSON_NUMBER) ? v->number : fallback;
}

static int64_t json_int(const Json* v, int64_t fallback) {
  return (v && v->type == JSON_NUMBER) ? (int64_t)v->number : fallback;
}

static const char* json_str(const Json* v, const char* fallback) {
  return (v && v->type == JSON_STRING) ? v->string : fallback;
}

/* =============================================================================
 * 4x4 matrices (column-major, as in glTF)
 * ========================================================================== */

typedef struct {
  f32 m[16];
} Mat4;

static Mat4 mat4_identity(void) {
  Mat4 r = { { 0 } };
  r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
  return r;
}

static Mat4 mat4_mul(Mat4 a, Mat4 b) {
  Mat4 r;
  for (u32 col = 0; col < 4; col++)
    for (u32 row = 0; row < 4; row++) {
      f32 s = 0;
      for (u32 k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[col * 4 + k];
      r.m[col * 4 + row] = s;
    }
  return r;
}

static Vec3 mat4_transform_point(Mat4 a, Vec3 p) {
  return vec3(
      a.m[0] * p.x + a.m[4] * p.y + a.m[8] * p.z + a.m[12],
      a.m[1] * p.x + a.m[5] * p.y + a.m[9] * p.z + a.m[13],
      a.m[2] * p.x + a.m[6] * p.y + a.m[10] * p.z + a.m[14]
  );
}

static Vec3 mat4_transform_dir(Mat4 a, Vec3 d) {
  return vec3(
      a.m[0] * d.x + a.m[4] * d.y + a.m[8] * d.z,
      a.m[1] * d.x + a.m[5] * d.y + a.m[9] * d.z,
      a.m[2] * d.x + a.m[6] * d.y + a.m[10] * d.z
  );
}

// node.matrix, or T * R * S from translation / rotation / scale
static Mat4 gltf_node_local_matrix(const Json* node) {
  const Json* matrix = json_get(node, "matrix");
  if (json_len(matrix) == 16) {
    Mat4 r;
    for (u32 i = 0; i < 16; i++) r.m[i] = (f32)json_num(json_at(matrix, i), 0);
    return r;
  }
  const Json* t = json_get(node, "translation");
  const Json* q = json_get(node, "rotation");
  const Json* s = json_get(node, "scale");
  f32 tx = (f32)json_num(json_at(t, 0), 0), ty = (f32)json_num(json_at(t, 1), 0),
      tz = (f32)json_num(json_at(t, 2), 0);
  f32 qx = (f32)json_num(json_at(q, 0), 0), qy = (f32)json_num(json_at(q, 1), 0),
      qz = (f32)json_num(json_at(q, 2), 0), qw = (f32)json_num(json_at(q, 3), 1);
  f32 sx = (f32)json_num(json_at(s, 0), 1), sy = (f32)json_num(json_at(s, 1), 1),
      sz = (f32)json_num(json_at(s, 2), 1);

  Mat4 r = mat4_identity();
  r.m[0] = (1 - 2 * (qy * qy + qz * qz)) * sx;
  r.m[1] = (2 * (qx * qy + qz * qw)) * sx;
  r.m[2] = (2 * (qx * qz - qy * qw)) * sx;
  r.m[4] = (2 * (qx * qy - qz * qw)) * sy;
  r.m[5] = (1 - 2 * (qx * qx + qz * qz)) * sy;
  r.m[6] = (2 * (qy * qz + qx * qw)) * sy;
  r.m[8] = (2 * (qx * qz + qy * qw)) * sz;
  r.m[9] = (2 * (qy * qz - qx * qw)) * sz;
  r.m[10] = (1 - 2 * (qx * qx + qy * qy)) * sz;
  r.m[12] = tx;
  r.m[13] = ty;
  r.m[14] = tz;
  return r;
}

/* =============================================================================
 * glTF document
 * ========================================================================== */

#define GLTF_FLOAT 5126
#define GLTF_UNSIGNED_BYTE 5121
#define GLTF_UNSIGNED_SHORT 5123
#define GLTF_UNSIGNED_INT 5125

typedef struct {
  Json root;
  String json_text;
  Array buffers;      // String (binary data)
  Array textures;     // Tela* per glTF texture index (may be NULL)
  Array materials;    // Material per glTF material index
  bool has_emitters;  // any material with a non-zero emissiveFactor
} Gltf;

// set by the loader; selects the background (sky vs. black)
static bool g_scene_has_emitters = false;

// emissiveFactor * KHR_materials_emissive_strength (defaults to black)
static Color gltf_material_emission(const Json* mat) {
  const Json* factor = json_get(mat, "emissiveFactor");
  f32 strength = (f32)json_num(
      json_get(json_get(json_get(mat, "extensions"), "KHR_materials_emissive_strength"), "emissiveStrength"),
      1.0
  );
  return (Color){
    (f32)json_num(json_at(factor, 0), 0) * strength,
    (f32)json_num(json_at(factor, 1), 0) * strength,
    (f32)json_num(json_at(factor, 2), 0) * strength,
    1.0f,
  };
}

// glTF is Y-up; this engine's camera orbit math is Z-up
static Vec3 to_engine_coords(Vec3 v) {
  return vec3(v.x, -v.z, v.y);
}

static const u8* gltf_buffer_view_data(Gltf* gltf, int64_t view_index, u32* out_len, u32* out_stride) {
  const Json* view = json_at(json_get(&gltf->root, "bufferViews"), (u32)view_index);
  if (!view) return NULL;
  int64_t buffer_index = json_int(json_get(view, "buffer"), 0);
  if (buffer_index < 0 || (u32)buffer_index >= gltf->buffers.length) return NULL;
  String* buffer = (String*)get_array_element(&gltf->buffers, (u32)buffer_index);
  u32 offset = (u32)json_int(json_get(view, "byteOffset"), 0);
  u32 length = (u32)json_int(json_get(view, "byteLength"), 0);
  if (!buffer->data || (u64)offset + length > buffer->length) return NULL;
  if (out_len) *out_len = length;
  if (out_stride) *out_stride = (u32)json_int(json_get(view, "byteStride"), 0);
  return (const u8*)buffer->data + offset;
}

static u32 gltf_component_size(int64_t component_type) {
  switch (component_type) {
    case GLTF_UNSIGNED_BYTE: return 1;
    case GLTF_UNSIGNED_SHORT: return 2;
    default: return 4;
  }
}

static u32 gltf_type_components(const char* type) {
  if (strcmp(type, "SCALAR") == 0) return 1;
  if (strcmp(type, "VEC2") == 0) return 2;
  if (strcmp(type, "VEC3") == 0) return 3;
  if (strcmp(type, "VEC4") == 0) return 4;
  return 0;
}

// Reads accessor element `i`, component `c` as a float (or integer index)
typedef struct {
  const u8* data;
  u32 count;
  u32 stride;
  u32 components;
  int64_t component_type;
} GltfAccessor;

static bool gltf_accessor(Gltf* gltf, int64_t accessor_index, GltfAccessor* out) {
  const Json* acc = json_at(json_get(&gltf->root, "accessors"), (u32)accessor_index);
  if (!acc) return false;
  u32 view_len = 0, view_stride = 0;
  const u8* base = gltf_buffer_view_data(
      gltf, json_int(json_get(acc, "bufferView"), -1), &view_len, &view_stride
  );
  if (!base) return false;
  out->component_type = json_int(json_get(acc, "componentType"), GLTF_FLOAT);
  out->components = gltf_type_components(json_str(json_get(acc, "type"), ""));
  out->count = (u32)json_int(json_get(acc, "count"), 0);
  u32 elem_size = gltf_component_size(out->component_type) * out->components;
  out->stride = view_stride ? view_stride : elem_size;
  u32 offset = (u32)json_int(json_get(acc, "byteOffset"), 0);
  out->data = base + offset;
  if (out->components == 0 || out->count == 0) return false;
  if ((u64)offset + (u64)out->stride * (out->count - 1) + elem_size > view_len) return false;
  return true;
}

static f32 gltf_read_float(const GltfAccessor* a, u32 i, u32 c) {
  const u8* p = a->data + (u64)a->stride * i;
  f32 v;
  memcpy(&v, p + c * sizeof(f32), sizeof(f32));
  return v;
}

static u32 gltf_read_index(const GltfAccessor* a, u32 i) {
  const u8* p = a->data + (u64)a->stride * i;
  switch (a->component_type) {
    case GLTF_UNSIGNED_BYTE: return p[0];
    case GLTF_UNSIGNED_SHORT: {
      u16 v;
      memcpy(&v, p, 2);
      return v;
    }
    default: {
      u32 v;
      memcpy(&v, p, 4);
      return v;
    }
  }
}

/* =============================================================================
 * Textures (embedded PNG/JPG bufferViews or external URIs)
 * ========================================================================== */

static Tela* gltf_load_image(Gltf* gltf, int64_t image_index) {
  const Json* image = json_at(json_get(&gltf->root, "images"), (u32)image_index);
  if (!image) return NULL;

  const char* uri = json_str(json_get(image, "uri"), NULL);
  if (uri) {
    char path[512];
    snprintf(path, sizeof(path), "%s%s", GLTF_BASE_DIR, uri);
    return io_read_image(path);
  }

  // embedded image: dump the bufferView bytes to a temp file, decode with ffmpeg
  u32 len = 0;
  const u8* data =
      gltf_buffer_view_data(gltf, json_int(json_get(image, "bufferView"), -1), &len, NULL);
  if (!data) return NULL;
  const char* mime = json_str(json_get(image, "mimeType"), "image/png");
  const char* ext = strcmp(mime, "image/jpeg") == 0 ? "jpg" : "png";
  char temp_path[128];
  snprintf(temp_path, sizeof(temp_path), "temp_gltf_image_%d.%s", (int)image_index, ext);
  FILE* f = fopen(temp_path, "wb");
  if (!f) return NULL;
  fwrite(data, 1, len, f);
  fclose(f);
  Tela* tela = io_read_image(temp_path);
  remove(temp_path);
  return tela;
}

static void gltf_load_textures(Gltf* gltf) {
  const Json* textures = json_get(&gltf->root, "textures");
  u32 n = json_len(textures);
  gltf->textures = new_array(n ? n : 1, sizeof(Tela*));
  for (u32 i = 0; i < n; i++) {
    int64_t source = json_int(json_get(json_at(textures, i), "source"), -1);
    Tela* tela = source >= 0 ? gltf_load_image(gltf, source) : NULL;
    if (!tela) fprintf(stderr, "scene_raytrace_gltf: failed to load texture %u\n", i);
    push_array(&gltf->textures, &tela);
  }
}

/* =============================================================================
 * Materials
 * ========================================================================== */

typedef struct {
  Material material;
  Color base_color;
  Tela* texture;
} GltfMaterial;

static GltfMaterial gltf_build_material(Gltf* gltf, const Json* mat) {
  GltfMaterial out = { 0 };
  out.base_color = COLOR_WHITE;
  out.material = build_diffuse_material();
  if (!mat) return out;

  const char* name = json_str(json_get(mat, "name"), "");
  const Json* pbr = json_get(mat, "pbrMetallicRoughness");
  const Json* factor = json_get(pbr, "baseColorFactor");
  if (json_len(factor) == 4) {
    out.base_color = (Color){
      (f32)json_num(json_at(factor, 0), 1),
      (f32)json_num(json_at(factor, 1), 1),
      (f32)json_num(json_at(factor, 2), 1),
      (f32)json_num(json_at(factor, 3), 1),
    };
  }
  f32 metallic = (f32)json_num(json_get(pbr, "metallicFactor"), 1);
  f32 roughness = (f32)json_num(json_get(pbr, "roughnessFactor"), 1);

  const Json* base_tex = json_get(pbr, "baseColorTexture");
  if (base_tex) {
    int64_t idx = json_int(json_get(base_tex, "index"), -1);
    if (idx >= 0 && (u32)idx < gltf->textures.length)
      out.texture = *(Tela**)get_array_element(&gltf->textures, (u32)idx);
  }

  // pbrt-v4 source material type, if the exporter kept it
  const char* pbrt_type = json_str(json_get(json_get(json_get(mat, "extras"), "pbrt"), "type"), "");
  Color emission = gltf_material_emission(mat);
  f32 emissive_sum = emission.red + emission.green + emission.blue;

  if (emissive_sum > 0.0f) {
    out.material = build_emissive_material();
    out.base_color = emission;
    out.texture = NULL;
  } else if (!gltf->has_emitters && strcmp(name, "Transluscent") == 0) {
    // lamp shades: no emitters were exported, so these become the light sources
    out.material = build_emissive_material();
    out.base_color = SCONCE_EMISSION;
    out.texture = NULL;
  } else if (strcmp(pbrt_type, "dielectric") == 0 || (json_get(mat, "extensions") &&
             json_get(json_get(mat, "extensions"), "KHR_materials_transmission"))) {
    f32 ior = (f32)json_num(json_get(json_get(json_get(mat, "extras"), "pbrt"), "eta"), 1.5);
    out.material = build_dielectric_material(ior);
    out.base_color = COLOR_WHITE;
  } else if (metallic > 0.5f) {
    out.material = build_metallic_material(roughness);
    out.base_color.alpha = 1.0f;
  } else {
    out.material = build_diffuse_material();
  }
  return out;
}

static void gltf_load_materials(Gltf* gltf) {
  const Json* materials = json_get(&gltf->root, "materials");
  u32 n = json_len(materials);
  gltf->materials = new_array(n ? n : 1, sizeof(GltfMaterial));
  gltf->has_emitters = false;
  for (u32 i = 0; i < n; i++) {
    Color e = gltf_material_emission(json_at(materials, i));
    if (e.red + e.green + e.blue > 0.0f) gltf->has_emitters = true;
  }
  g_scene_has_emitters = gltf->has_emitters;
  for (u32 i = 0; i < n; i++) {
    GltfMaterial m = gltf_build_material(gltf, json_at(materials, i));
    push_array(&gltf->materials, &m);
  }
}

/* =============================================================================
 * Meshes
 * ========================================================================== */

static Material material_mapper(Face face, void* ctx) {
  (void)face;
  return *(Material*)ctx;
}

static Color uniform_color_mapper(Vec3 v, void* ctx) {
  (void)v;
  return *(Color*)ctx;
}

static void gltf_add_primitive(Scene* scene, Gltf* gltf, const Json* prim, Mat4 world, const char* name) {
  int64_t mode = json_int(json_get(prim, "mode"), 4);
  if (mode != 4) {
    fprintf(stderr, "scene_raytrace_gltf: skipping non-triangle primitive in '%s'\n", name);
    return;
  }
  const Json* attributes = json_get(prim, "attributes");
  GltfAccessor pos_acc, uv_acc, idx_acc;
  if (!gltf_accessor(gltf, json_int(json_get(attributes, "POSITION"), -1), &pos_acc) ||
      pos_acc.component_type != GLTF_FLOAT || pos_acc.components != 3) {
    fprintf(stderr, "scene_raytrace_gltf: bad POSITION accessor in '%s'\n", name);
    return;
  }
  bool has_uv = gltf_accessor(gltf, json_int(json_get(attributes, "TEXCOORD_0"), -1), &uv_acc) &&
                uv_acc.component_type == GLTF_FLOAT && uv_acc.components == 2;
  bool has_indices = gltf_accessor(gltf, json_int(json_get(prim, "indices"), -1), &idx_acc);

  int64_t mat_index = json_int(json_get(prim, "material"), -1);
  GltfMaterial gmat = { .material = build_diffuse_material(), .base_color = COLOR_WHITE };
  if (mat_index >= 0 && (u32)mat_index < gltf->materials.length)
    gmat = *(GltfMaterial*)get_array_element(&gltf->materials, (u32)mat_index);
  bool textured = gmat.texture != NULL && has_uv;

  Mesh mesh = { 0 };
  mesh.name = create_string(name);
  mesh.vertices = new_array(pos_acc.count, sizeof(Vec3));
  mesh.normals = new_array(0, sizeof(Vec3));
  for (u32 i = 0; i < pos_acc.count; i++) {
    Vec3 p = vec3(
        gltf_read_float(&pos_acc, i, 0),
        gltf_read_float(&pos_acc, i, 1),
        gltf_read_float(&pos_acc, i, 2)
    );
    Vec3 v = to_engine_coords(mat4_transform_point(world, p));
    push_array(&mesh.vertices, &v);
  }

  u32 n_indices = has_indices ? idx_acc.count : pos_acc.count;
  u32 n_faces = n_indices / 3;
  mesh.faces = new_array(n_faces ? n_faces : 1, sizeof(Face));
  mesh.tex_coords = new_array(textured ? n_faces * 3 : 0, sizeof(Vec2));
  for (u32 f = 0; f < n_faces; f++) {
    Face face = { 0 };
    for (u32 j = 0; j < 3; j++) {
      u32 k = 3 * f + j;
      u32 vi = has_indices ? gltf_read_index(&idx_acc, k) : k;
      if (vi >= pos_acc.count) vi = 0;
      face.vertex_indices[j] = vi;
    }
    if (textured) {
      // glTF UV origin is top-left, tela textures are sampled bottom-up: flip v.
      // Shift each face's UVs by an integer so they stay non-negative (texture wraps).
      Vec2 uvs[3];
      f32 min_u = INFINITY, min_v = INFINITY;
      for (u32 j = 0; j < 3; j++) {
        u32 vi = face.vertex_indices[j];
        uvs[j] = vec2(gltf_read_float(&uv_acc, vi, 0), 1.0f - gltf_read_float(&uv_acc, vi, 1));
        min_u = fminf(min_u, uvs[j].x);
        min_v = fminf(min_v, uvs[j].y);
      }
      Vec2 shift = vec2(-floorf(min_u), -floorf(min_v));
      for (u32 j = 0; j < 3; j++) {
        Vec2 uv = add_vec2(uvs[j], shift);
        face.tex_coord_indices[j] = mesh.tex_coords.length;
        push_array(&mesh.tex_coords, &uv);
      }
    }
    push_array(&mesh.faces, &face);
  }

  if (textured) add_texture_mesh(&mesh, gmat.texture);
  map_colors_mesh(&mesh, uniform_color_mapper, &gmat.base_color);
  map_triangles_materials_mesh(&mesh, material_mapper, &gmat.material);

  Array triangles = get_triangles_mesh(&mesh);
  Array elems = triangles_to_scene_elems(triangles);
  add_scene_elems_scene(scene, elems);
  free_array(&elems);
  free_array(&triangles);
}

/* =============================================================================
 * Scene graph traversal
 * ========================================================================== */

typedef struct {
  bool found;
  Vec3 position;
  Vec3 forward;
  f32 yfov;
} GltfCamera;

static void gltf_visit_node(Scene* scene, Gltf* gltf, int64_t node_index, Mat4 parent, GltfCamera* camera, u32 depth) {
  const Json* node = json_at(json_get(&gltf->root, "nodes"), (u32)node_index);
  if (!node || depth > 64) return;
  Mat4 world = mat4_mul(parent, gltf_node_local_matrix(node));

  int64_t mesh_index = json_int(json_get(node, "mesh"), -1);
  if (mesh_index >= 0) {
    const Json* mesh = json_at(json_get(&gltf->root, "meshes"), (u32)mesh_index);
    const char* name = json_str(json_get(mesh, "name"), json_str(json_get(node, "name"), "mesh"));
    const Json* prims = json_get(mesh, "primitives");
    for (u32 i = 0; i < json_len(prims); i++)
      gltf_add_primitive(scene, gltf, json_at(prims, i), world, name);
  }

  int64_t camera_index = json_int(json_get(node, "camera"), -1);
  if (camera_index >= 0 && !camera->found) {
    const Json* cam = json_at(json_get(&gltf->root, "cameras"), (u32)camera_index);
    camera->found = true;
    camera->position = mat4_transform_point(world, vec3(0, 0, 0));
    camera->forward = normalize_vec3(mat4_transform_dir(world, vec3(0, 0, -1)));
    camera->yfov = (f32)json_num(json_get(json_get(cam, "perspective"), "yfov"), 1.0);
  }

  const Json* children = json_get(node, "children");
  for (u32 i = 0; i < json_len(children); i++)
    gltf_visit_node(scene, gltf, json_int(json_at(children, i), -1), world, camera, depth + 1);
}

/* =============================================================================
 * Extra light (the glTF has no emitters)
 * ========================================================================== */

static void add_quad_light(Scene* scene, Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, Color emission) {
  Mesh mesh = { 0 };
  mesh.name = create_string("ceiling_light");
  mesh.vertices = new_array(4, sizeof(Vec3));
  push_array(&mesh.vertices, &p0);
  push_array(&mesh.vertices, &p1);
  push_array(&mesh.vertices, &p2);
  push_array(&mesh.vertices, &p3);
  mesh.tex_coords = new_array(0, sizeof(Vec2));
  mesh.normals = new_array(0, sizeof(Vec3));
  mesh.colors = new_array(4, sizeof(Color));
  for (u32 i = 0; i < 4; i++) push_array(&mesh.colors, &emission);
  mesh.faces = new_array(2, sizeof(Face));
  Face face0 = { .vertex_indices = { 0, 1, 2 } };
  Face face1 = { .vertex_indices = { 0, 2, 3 } };
  push_array(&mesh.faces, &face0);
  push_array(&mesh.faces, &face1);

  Material emissive = build_emissive_material();
  map_triangles_materials_mesh(&mesh, material_mapper, &emissive);

  Array triangles = get_triangles_mesh(&mesh);
  Array elems = triangles_to_scene_elems(triangles);
  add_scene_elems_scene(scene, elems);
  free_array(&elems);
  free_array(&triangles);
}

/* =============================================================================
 * Loading
 * ========================================================================== */

static Scene load_gltf_scene(const char* path, GltfCamera* out_camera) {
  Gltf gltf = { 0 };
  gltf.json_text = io_read_file(path);
  if (!gltf.json_text.data) {
    fprintf(stderr, "scene_raytrace_gltf: failed to read '%s'\n", path);
    exit(1);
  }
  JsonParser jp = { gltf.json_text.data, false };
  gltf.root = json_parse_value(&jp);
  if (jp.error || gltf.root.type != JSON_OBJECT) {
    fprintf(stderr, "scene_raytrace_gltf: invalid JSON in '%s'\n", path);
    exit(1);
  }

  const Json* buffers = json_get(&gltf.root, "buffers");
  gltf.buffers = new_array(json_len(buffers) ? json_len(buffers) : 1, sizeof(String));
  for (u32 i = 0; i < json_len(buffers); i++) {
    const char* uri = json_str(json_get(json_at(buffers, i), "uri"), "");
    char buffer_path[512];
    snprintf(buffer_path, sizeof(buffer_path), "%s%s", GLTF_BASE_DIR, uri);
    String data = io_read_file(buffer_path);
    if (!data.data) fprintf(stderr, "scene_raytrace_gltf: failed to read buffer '%s'\n", buffer_path);
    push_array(&gltf.buffers, &data);
  }

  gltf_load_textures(&gltf);
  gltf_load_materials(&gltf);

  Scene scene = new_kscene(20);
  *out_camera = (GltfCamera){ 0 };

  int64_t scene_index = json_int(json_get(&gltf.root, "scene"), 0);
  const Json* gscene = json_at(json_get(&gltf.root, "scenes"), (u32)scene_index);
  const Json* roots = json_get(gscene, "nodes");
  for (u32 i = 0; i < json_len(roots); i++)
    gltf_visit_node(&scene, &gltf, json_int(json_at(roots, i), -1), mat4_identity(), out_camera, 0);

  // fallback ceiling panel light for living_room_core.gltf (no emitters):
  // centred in the room, just below the ceiling (y = 2.879)
  f32 y = 2.85f;
  f32 cx = 2.56f, cz = -1.8f, hx = 0.6f, hz = 0.4f;
  if (!gltf.has_emitters) add_quad_light(
      &scene,
      to_engine_coords(vec3(cx - hx, y, cz - hz)),
      to_engine_coords(vec3(cx + hx, y, cz - hz)),
      to_engine_coords(vec3(cx + hx, y, cz + hz)),
      to_engine_coords(vec3(cx - hx, y, cz + hz)),
      CEILING_EMISSION
  );

  scene.vtable->rebuild_scene(&scene);

  // textures stay alive (referenced by triangles); the rest can go
  for (u32 i = 0; i < gltf.buffers.length; i++)
    free(((String*)get_array_element(&gltf.buffers, i))->data);
  free_array(&gltf.buffers);
  free_array(&gltf.textures);
  free_array(&gltf.materials);
  json_free(&gltf.root);
  free(gltf.json_text.data);

  return scene;
}

/* =============================================================================
 * Types
 * ========================================================================== */

typedef struct {
  Tela* tela;
  Window* window;
  Camera* camera;
  Scene* scene;
  Vec3 cam_speed;
} App;

/* =============================================================================
 * Global State (for input handling)
 * ========================================================================== */

static bool g_mouse_down = false;
static Vec2 g_mouse_pos = { 0 };

/* =============================================================================
 * Animation Loop
 * ========================================================================== */

// daylight sky seen (and lighting the room) through the windows; scenes that
// carry their own emitters (e.g. kitchen.gltf's window area light) get black
static inline Color render_background_sky(Ray ray, void* ctx) {
  (void)ctx;
  if (g_scene_has_emitters) return (Color){ 0.0f, 0.0f, 0.0f, 1.0f };
  f32 t = clamp(0.5f * (ray.dir.z + 1.0f), 0.0f, 1.0f);  // engine is Z-up
  Color horizon = { 2.0f, 1.9f, 1.7f, 1.0f };
  Color zenith = { 1.2f, 1.5f, 2.2f, 1.0f };
  return lerp_color(horizon, zenith, t);
}

static void on_frame(f32 dt, f32 time, void* ctx) {
  App* app = (App*)ctx;
  (void)time;

  // Update camera position from WASD movement
  Vec3 world_speed = to_world_coord_camera(app->camera, app->cam_speed);
  app->camera->position = add_vec3(app->camera->position, scale_vec3(world_speed, dt));
  app->camera->look_at = add_vec3(app->camera->look_at, scale_vec3(world_speed, dt));
  if (!equals_vec3(app->cam_speed, vec3(0, 0, 0)))
    app->tela->iterations = 1;

  // Render
  RaytraceParams params = {
    .samples_per_pixel = 3,
    .bounces = BOUNCES,
    .variance = 0.001f,
    .gamma = 0.5f,
    .bilinear_texture = true,
    .is_biased = true,
    .camera = app->camera,
    .render_background = render_background_sky,
    .render_background_context = NULL,
    .exposed_tela = app->tela,
    .directional_light = NULL,
  };

  ray_trace_scene_parallel(app->scene, &params);

  // Update window title with FPS
  set_window_title(app->window, format_string("FPS: %.2f", 1.0f / dt));

  // Present the frame
  paint_window(app->window, app->tela);
}

static void on_close(Window* window, void* ctx) {
  (void)window;
  Loop* animation = (Loop*)ctx;
  stop_loop(animation);
}

/* =============================================================================
 * Input Handlers
 * ========================================================================== */

static void on_mouse_down(Window* window, i32 x, i32 y, u32 button, void* ctx) {
  (void)window;
  (void)button;
  (void)ctx;
  g_mouse_down = true;
  g_mouse_pos = vec2((f32)x, (f32)y);
}

static void on_mouse_up(Window* window, i32 x, i32 y, u32 button, void* ctx) {
  (void)window;
  (void)x;
  (void)y;
  (void)button;
  (void)ctx;
  g_mouse_down = false;
}

static void on_mouse_move(Window* window, i32 x, i32 y, void* ctx) {
  (void)window;
  if (!g_mouse_down)
    return;

  Vec2 new_pos = vec2((f32)x, (f32)y);
  if (equals_vec2(new_pos, g_mouse_pos))
    return;

  App* app = (App*)ctx;
  Vec2 delta = sub_vec2(new_pos, g_mouse_pos);

  Vec3 orbit = get_camera_orbit(app->camera);
  f32 theta_delta = -2.0f * PI * (delta.x / WIDTH);
  f32 phi_delta = -2.0f * PI * (delta.y / HEIGHT);

  set_orbit_camera(app->camera, orbit.x, orbit.y + theta_delta, orbit.z + phi_delta);
  g_mouse_pos = new_pos;
  app->tela->iterations = 1;
}

static void on_mouse_scroll(Window* window, i32 delta_y, void* ctx) {
  (void)window;
  App* app = (App*)ctx;

  Vec3 orbit = get_camera_orbit(app->camera);
  f32 new_radius = orbit.x + delta_y * 0.1f;

  set_orbit_camera(app->camera, new_radius, orbit.y, orbit.z);
  app->tela->iterations = 1;
}

static void on_key_down(Window* window, u32 keycode, void* ctx) {
  (void)window;
  App* app = (App*)ctx;
  const f32 magnitude = 1.0f;
  if (keycode == SDLK_w) app->cam_speed = vec3(0, 0, magnitude);
  if (keycode == SDLK_s) app->cam_speed = vec3(0, 0, -magnitude);
  if (keycode == SDLK_a) app->cam_speed = vec3(-magnitude, 0, 0);
  if (keycode == SDLK_d) app->cam_speed = vec3(magnitude, 0, 0);
  app->tela->iterations = 1;
}

static void on_key_up(Window* window, u32 keycode, void* ctx) {
  (void)window;
  (void)keycode;
  App* app = (App*)ctx;
  app->cam_speed = vec3(0, 0, 0);
}

static void register_input_handlers(Window* window, App* app) {
  on_mouse_down_window(window, on_mouse_down, app);
  on_mouse_up_window(window, on_mouse_up, app);
  on_mouse_move_window(window, on_mouse_move, app);
  on_mouse_scroll_window(window, on_mouse_scroll, app);
  on_key_down_window(window, on_key_down, app);
  on_key_up_window(window, on_key_up, app);
}

/* =============================================================================
 * Main
 * ========================================================================== */

static Camera build_scene_camera(const GltfCamera* gcam) {
  Vec3 cam_pos = vec3(4.5f, 1.2f, -1.8f);
  Vec3 forward = vec3(-1, 0, 0);
  f32 yfov = 1.0f;
  if (gcam->found) {
    cam_pos = gcam->position;
    forward = gcam->forward;
    yfov = gcam->yfov;
  }
  // orbit pivot a couple of meters in front of the camera
  Vec3 cam_lookat = add_vec3(cam_pos, scale_vec3(forward, 2.0f));
  cam_pos = to_engine_coords(cam_pos);
  cam_lookat = to_engine_coords(cam_lookat);

  // yfov is the vertical field of view in radians
  f32 distance_to_plane = 0.5f / tanf(yfov * 0.5f);
  Camera camera = create_camera(cam_pos, cam_lookat, distance_to_plane);

  // create_camera doesn't orient the basis towards look_at, only set_orbit_camera does
  Vec3 diff = sub_vec3(cam_pos, cam_lookat);
  f32 radius = length_vec3(diff);
  f32 phi = radius > 1e-6f ? asinf(clamp(diff.z / radius, -1.0f, 1.0f)) : 0.0f;
  f32 theta = atan2f(diff.y, diff.x);
  set_orbit_camera(&camera, radius, theta, phi);
  return camera;
}

int main(void) {
  GltfCamera gcam;
  Scene scene = load_gltf_scene(GLTF_FILE, &gcam);
  Camera camera = build_scene_camera(&gcam);

  Tela* tela = new_tela(WIDTH, HEIGHT);
  Window* window = new_window(WIDTH * 2, HEIGHT * 2, "Living Room");

  App app = {
    .tela = tela,
    .window = window,
    .camera = &camera,
    .scene = &scene,
    .cam_speed = vec3(0, 0, 0),
  };

  Loop* animation = loop(on_frame, &app);

  on_close_window(window, on_close, animation);
  register_input_handlers(window, &app);

  play_loop(animation);

  return 0;
}

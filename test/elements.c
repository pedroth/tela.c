#include "../src/index.c"

enum { WIDTH = 640, HEIGHT = 480 };

typedef struct {
  Tela* tela;
  Window* window;
  Camera camera;
  Scene scene;
  bool mouse_down;
  Vec2 mouse;
} App;

static Color normal_shot(Ray ray, void* context) {
  Scene* scene = context;
  f32 t = 0.0f;
  for (u32 i = 0; i < 256 && t < 100.0f; i++) {
    Vec3 point = trace_ray(ray, t);
    f32 distance = distance_to_point_scene(scene, point, NULL);
    if (fabsf(distance) < 1e-5f) {
      SceneElem* elem = get_elem_near_scene(scene, point);
      Vec3 normal = normal_to_point_scene_elem(elem, point);
      return (Color){ (normal.x + 1.0f) * 0.5f,
                      (normal.y + 1.0f) * 0.5f,
                      (normal.z + 1.0f) * 0.5f, 1.0f };
    }
    t += fabsf(distance);
  }
  return COLOR_BLACK;
}

static void on_frame(f32 dt, f32 time, void* context) {
  (void)time;
  App* app = context;
  ray_map_camera_parallel(&app->camera, app->tela, normal_shot, &app->scene);
  char title[64];
  snprintf(title, sizeof(title), "Elements | FPS: %.0f", dt > 0 ? 1.0f / dt : 0.0f);
  set_window_title(app->window, title);
  paint_window(app->window, app->tela);
}

static void on_close(Window* window, void* context) {
  (void)window;
  stop_loop(context);
}

static void on_mouse_down(Window* window, i32 x, i32 y, u32 button, void* context) {
  (void)window;
  (void)button;
  App* app = context;
  app->mouse_down = true;
  app->mouse = vec2((f32)x, (f32)y);
}

static void on_mouse_up(Window* window, i32 x, i32 y, u32 button, void* context) {
  (void)window;
  (void)x;
  (void)y;
  (void)button;
  App* app = context;
  app->mouse_down = false;
}

static void on_mouse_move(Window* window, i32 x, i32 y, void* context) {
  (void)window;
  App* app = context;
  Vec2 mouse = vec2((f32)x, (f32)y);
  if (!app->mouse_down || equals_vec2(mouse, app->mouse))
    return;
  Vec2 delta = sub_vec2(mouse, app->mouse);
  Vec3 orbit = get_camera_orbit(&app->camera);
  set_orbit_camera(&app->camera, orbit.x,
                   orbit.y - 2.0f * PI * delta.x / WIDTH,
                   orbit.z - 2.0f * PI * delta.y / HEIGHT);
  app->mouse = mouse;
}

static void on_mouse_scroll(Window* window, i32 delta_y, void* context) {
  (void)window;
  App* app = context;
  Vec3 orbit = get_camera_orbit(&app->camera);
  set_orbit_camera(&app->camera, fmaxf(0.1f, orbit.x + delta_y * 0.1f),
                   orbit.y, orbit.z);
}

int main(void) {
  Tela* tela = new_tela(WIDTH, HEIGHT);
  Window* window = new_window(WIDTH, HEIGHT, "Elements");
  if (!window) {
    free_tela(tela);
    return 1;
  }

  App app = {
    .tela = tela,
    .window = window,
    .camera = create_camera(vec3(5, 0, 0), vec3(0, 0, 0), 1.0f),
    .scene = new_naive_scene(),
  };
  Sphere sphere = build_sphere(vec3(0, -1.5f, 0), 0.1f);
  Line line = build_line(vec3(0, 0, -1), vec3(0, 0, 1));
  Triangle triangle = build_triangle(vec3(0, 1, -1), vec3(0, 2, -1),
                                     vec3(0, 1.5f, 1));
  line.radius = 0.1f;
  triangle.radius = 0.1f;
  add_scene_elem_scene(&app.scene, build_scene_elem_sphere(sphere));
  add_scene_elem_scene(&app.scene, build_scene_elem_line(line));
  add_scene_elem_scene(&app.scene, build_scene_elem_triangle(triangle));

  Loop* animation = loop(on_frame, &app);
  on_close_window(window, on_close, animation);
  on_mouse_down_window(window, on_mouse_down, &app);
  on_mouse_up_window(window, on_mouse_up, &app);
  on_mouse_move_window(window, on_mouse_move, &app);
  on_mouse_scroll_window(window, on_mouse_scroll, &app);
  play_loop(animation);

  free_loop(animation);
  free_scene(&app.scene);
  free_window(window);
  free_tela(tela);
  return 0;
}

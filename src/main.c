#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define SDL_MAIN_USE_CALLBACKS
#include <SDL3/SDL_main.h>

#include "common.h"
#include "gui.h"
#include "draw.h"

#define MIME_TYPES_LEN 1
static const char *mime_types[MIME_TYPES_LEN] = { "image/png" };

#define TEXTURE_COUNT 10

#define SYMBOL_COUNT 10

static Symbol symbols[SYMBOL_COUNT] = {0};
static size_t symbol_ptr = 0;
static bool shutting_down = false;

#define Err(...) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, __VA_ARGS__)

static const void* read_clipboard_data(void *userdata, const char *mime_type, size_t *size)
{
	ClipboardPng *png = userdata;
	void *data = NULL;

	*size = 0;
	if (!mime_type || strcmp(mime_type, "image/png") != 0) {
		return NULL;
	}

	*size = png->size;
	return png->data;
}

static void clean_clipboard_data(void *userdata)
{
	ClipboardPng *png = userdata;

	/* Only clean if it isn't this app that is providing the data. Eg. We're
	 * not actively taking a screenshot */
	if (!shutting_down && !png->ctx->action.take_screenshot) {
		symbol_ptr = 0;
		memset(symbols, 0, sizeof(symbols));
		png->ctx->clipboard_data_provider = false;
	}

	SDL_free(png->data);
	SDL_free(png);
}

static void copy_surface_to_clipboard(Context *ctx, SDL_Surface *surface)
{
	SDL_IOStream *stream = SDL_IOFromDynamicMem();
	if (!stream) {
		return;
	}

	if (!SDL_SavePNG_IO(surface, stream, false)) {
		Err("SDL_SavePNG_IO failed: %s", SDL_GetError());
		SDL_CloseIO(stream);
		return;
	}
	Sint64 size = SDL_TellIO(stream);
	SDL_PropertiesID props = SDL_GetIOProperties(stream);
	void *data = SDL_GetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL);

	if (size <= 0 || (Uint64) size > SIZE_MAX || !data) {
		SDL_CloseIO(stream);
		Err("Invalid cliboard PNG buffer");
		return;
	}

	ClipboardPng *png = SDL_malloc(sizeof(*png));
	if (!png) {
		Err("SDL_malloc failed: %s", SDL_GetError());
		SDL_CloseIO(stream);
		return;
	}

	if (!SDL_SetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL)) {
		Err("SDL_SetPointerProperty failed: %s", SDL_GetError());
		SDL_free(png);
		SDL_CloseIO(stream);
		return;
	}
	SDL_CloseIO(stream);

	*png = (ClipboardPng) { .ctx = ctx, .data = data, .size = (size_t) size };

	if (!SDL_SetClipboardData(read_clipboard_data, clean_clipboard_data, png, mime_types, MIME_TYPES_LEN)) {
		Err("SDL_SetClipboardData failed: %s", SDL_GetError());
		SDL_ClearClipboardData();
		ctx->clipboard_data_provider = false;
		return;
	}

	ctx->clipboard_data_provider = true;
}

static bool read_image_from_clipboard(Context *ctx)
{
	bool result = false;
	SDL_IOStream *stream = NULL;
	u8 *data = NULL;
	size_t len = 0;
	float w, h;
	SDL_Surface *surface = NULL;

	data = SDL_GetClipboardData("image/png", &len);
	if (data == NULL) {
		Err("SDL_GetClipboardData failed: %s", SDL_GetError());
		goto out;
	}

	/* Clean up the current image */
	if (ctx->image != NULL) {
		SDL_DestroyTexture(ctx->image);
		ctx->image = NULL;
	}

	stream = SDL_IOFromMem(data, len);
	if (stream == NULL) {
		Err("SDL_IOFromMem failed: %s", SDL_GetError());
		goto out;
	}

	// We only handle PNG so this should be fine...
	surface = SDL_LoadPNG_IO(stream, true);
	if (!surface) {
		Err("SDL_LoadPNG_IO failed: %s", SDL_GetError());
		goto out;
	}
	ctx->image = SDL_CreateTextureFromSurface(ctx->renderer, surface);
	if (ctx->image == NULL) {
		Err("SDL_CreateTextureFromSurface failed: %s", SDL_GetError());
		goto out;
	}

	if (!SDL_GetTextureSize(ctx->image, &w, &h)) {
		Err("SDL_GetTextureSize failed: %s", SDL_GetError());
		goto out;
	}

	if (!SDL_SetWindowSize(ctx->window, w, h)) {
		Err("SDL_SetWindowSize failed: %s", SDL_GetError());
		goto out;
	}

	/* Re-center the window */
	if (!SDL_SetWindowPosition(ctx->window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED)) {
		Err("SDL_SetWindowPosition failed: %s", SDL_GetError());
	}

	result = true;
out:
	if (surface != NULL) {
		SDL_DestroySurface(surface);
	}
	if (data != NULL) {
		SDL_free(data);
	}

	return result;
}

static int init_sdl(Context *ctx)
{
	int result = -1;

	memset(ctx, 0, sizeof(*ctx));

	if (!SDL_Init(SDL_INIT_VIDEO)) {
		Err("SDL_Init failed: %s", SDL_GetError());
		goto out;
	}

	if (!SDL_CreateWindowAndRenderer(PROGRAM_NAME " " PROGRAM_VERSION, 640, 480, 0, &ctx->window, &ctx->renderer)) {
		Err("SDL_CreateWindowAndRenderer failed: %s", SDL_GetError());
		goto out;
	}

	result = 0;
out:
	return result;
}

static void set_context_defaults(Context *ctx)
{
	ctx->imgui.fg_color[0] = 1.0f; // Red
	ctx->opt.size = DEFAULT_STROKE_WIDTH;
	ctx->opt.symbol_type = SYMBOL_BOX;
}

SDL_AppResult SDL_AppInit(void **appstate, int argc, char **argv)
{
	Context *ctx = SDL_calloc(1, sizeof(Context));
	if (ctx == NULL) {
		Err("SDL_calloc failed: %s", SDL_GetError());
		return SDL_APP_FAILURE;
	}
	*appstate = ctx;

	if (!SDL_CreateWindowAndRenderer(PROGRAM_NAME " " PROGRAM_VERSION, 640, 480, 0, &ctx->window, &ctx->renderer)) {
		Err("SDL_CreateWindowAndRenderer failed: %s", SDL_GetError());
		return SDL_APP_FAILURE;
	}

	if (gui_init(ctx) != 0) {
		Err("gui_init failed");
		return SDL_APP_FAILURE;
	}

	set_context_defaults(ctx);

	/* We don't get a clipboard update event when the program starts, so we need to check manually */
	if (SDL_HasClipboardData("image/png")) {
		read_image_from_clipboard(ctx);
	}

	return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event)
{
	SDL_AppResult ret_val = SDL_APP_CONTINUE;

	if (event->type == SDL_EVENT_QUIT) {
		ret_val = SDL_APP_SUCCESS;
		goto out;
	}

	Context *ctx = appstate;

	gui_process_event(event);

	if (!gui_has_keyboard(ctx)){
		switch (event->type) {
		case SDL_EVENT_KEY_DOWN:
			if (event->key.key == SDLK_ESCAPE) {
				ret_val = SDL_APP_SUCCESS;
				goto out;
			} else if (event->key.key == SDLK_Z && event->key.mod & SDL_KMOD_CTRL) {
				ctx->action.undo = true;
			} else if (event->key.key == SDLK_1) {
				ctx->opt.symbol_type = SYMBOL_BOX;
			} else if (event->key.key == SDLK_2) {
				ctx->opt.symbol_type = SYMBOL_BOX_FILL;
			} else if (event->key.key == SDLK_3) {
				ctx->opt.symbol_type = SYMBOL_LINE;
			} else if (event->key.key == SDLK_R) {
				ctx->imgui.fg_color[0] = 1.0f;
				ctx->imgui.fg_color[1] = 0.0f;
				ctx->imgui.fg_color[2] = 0.0f;
			} else if (event->key.key == SDLK_G) {
				ctx->imgui.fg_color[0] = 0.0f;
				ctx->imgui.fg_color[1] = 1.0f;
				ctx->imgui.fg_color[2] = 0.0f;
			} else if (event->key.key == SDLK_B) {
				ctx->imgui.fg_color[0] = 0.0f;
				ctx->imgui.fg_color[1] = 0.0f;
				ctx->imgui.fg_color[2] = 1.0f;
			} else if (event->key.key == SDLK_Y) {
				ctx->imgui.fg_color[0] = 1.0f;
				ctx->imgui.fg_color[1] = 1.0f;
				ctx->imgui.fg_color[2] = 0.0f;
			} else if (event->key.key == SDLK_P) {
				ctx->imgui.fg_color[0] = 1.0f;
				ctx->imgui.fg_color[1] = 0.0f;
				ctx->imgui.fg_color[2] = 1.0f;
			} else if (event->key.key == SDLK_W) {
				ctx->imgui.fg_color[0] = 1.0f;
				ctx->imgui.fg_color[1] = 1.0f;
				ctx->imgui.fg_color[2] = 1.0f;
			} else if (event->key.key == SDLK_N) {
				ctx->imgui.fg_color[0] = 0.0f;
				ctx->imgui.fg_color[1] = 0.0f;
				ctx->imgui.fg_color[2] = 0.0f;
			}
			break;

		}
	}

	if (!gui_has_mouse(ctx)) {
		switch (event->type) {
		case SDL_EVENT_CLIPBOARD_UPDATE:
			if (!ctx->clipboard_data_provider && SDL_HasClipboardData("image/png")) {
				if (!read_image_from_clipboard(ctx)) {
					Err("read_image_from_clipboard failed");
				}
			}
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
			if (event->button.button == SDL_BUTTON_LEFT) {
				ctx->active_symbol.color.r = 255 * ctx->imgui.fg_color[0];
				ctx->active_symbol.color.g = 255 * ctx->imgui.fg_color[1];
				ctx->active_symbol.color.b = 255 * ctx->imgui.fg_color[2];
				ctx->active_symbol.color.a = 255;
				ctx->active_symbol.start.x = event->button.x;
				ctx->active_symbol.start.y = event->button.y;
				ctx->active_symbol.type = ctx->opt.symbol_type;
				ctx->active_symbol.size = ctx->opt.size;
				ctx->action.lbutton_down = true;
			} else if (event->button.button == SDL_BUTTON_RIGHT) {
				ctx->action.rbutton_press ^= true;
			}
			break;
		case SDL_EVENT_MOUSE_MOTION:
			if (ctx->action.lbutton_down) {
				ctx->active_symbol.end.x = event->button.x;
				ctx->active_symbol.end.y = event->button.y;
				ctx->action.draw_symbol = true;
			}
			break;
		case SDL_EVENT_MOUSE_BUTTON_UP:
			if (event->button.button == SDL_BUTTON_LEFT) {
				ctx->action.lbutton_down = false;
				ctx->action.draw_symbol = false;
				ctx->action.take_screenshot = true;
				if (symbol_ptr < SYMBOL_COUNT) {
					memcpy(&symbols[symbol_ptr], &ctx->active_symbol, sizeof(ctx->active_symbol));
					symbol_ptr++;
				}
			}
			break;
		default:
			break;
		}
	}

out:
	return ret_val;
}

SDL_AppResult SDL_AppIterate(void *appstate)
{
	Context *ctx = appstate;
	gui_update(ctx);

	if (ctx->action.undo) {
		if (symbol_ptr > 0) {
			symbol_ptr--;
		}
		ctx->action.undo = false;
		ctx->action.take_screenshot = true;
	}

	SDL_SetRenderDrawColor(ctx->renderer, 0, 0, 0, 255);
	SDL_RenderClear(ctx->renderer);

	if (ctx->image != NULL) {
		SDL_RenderTexture(ctx->renderer, ctx->image, NULL, NULL);
		for (size_t i = 0; i < symbol_ptr; i++) {
			draw_symbol(ctx, &symbols[i]);
		}
		if (ctx->action.draw_symbol) {
			draw_symbol(ctx, &ctx->active_symbol);
		}
	}

	if (ctx->action.take_screenshot) {
		SDL_Surface *surf = SDL_RenderReadPixels(ctx->renderer, NULL);
		if (surf == NULL) {
			Err("SDL_RenderReadPixels: %s", SDL_GetError());
		} else {
			copy_surface_to_clipboard(ctx, surf);
			SDL_DestroySurface(surf);
		}

		/* It's important that the flag is reset after the clipboard has
		 * been updated.
		 *
		 * @see clean_clipboard_data */
		ctx->action.take_screenshot = false;
	}

	gui_render(ctx);

	SDL_RenderPresent(ctx->renderer);

	return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void *appstate, SDL_AppResult result)
{
	shutting_down = true;

	Context *ctx = appstate;
	if (ctx) {
		gui_shutdown(ctx);

		if (ctx->image != NULL) {
			SDL_DestroyTexture(ctx->image);
		}
		if (ctx->renderer != NULL) {
			SDL_DestroyRenderer(ctx->renderer);
		}
		if (ctx->window != NULL) {
			SDL_DestroyWindow(ctx->window);
		}
	}

	SDL_free(ctx);
}

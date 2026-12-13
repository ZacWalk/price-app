// app - views bars, the positions a run took and its equity. Read-only: it never trains, and writes no bars, runs or
// other research artifact.
//
// A ui::shell application: libdesktop owns the window, its menus, input, scale and drawing. The chart is one element,
// drawn as pixels into a picture and labelled over it; its agent session (docs/mcp.md) reads what it shows.

#include "libdesktop/ui.h"
#include "libdesktop/ui/dialogs.h"
#include "libdesktop/ui/shell.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bars.h"
#include "common.h"

namespace
{
	// Packed 0x00RRGGBB, the layout of the 32-bit picture the chart is drawn into (core::pixel_format::bgrx8).
	constexpr uint32_t COLOUR_BACKGROUND = 0x00101418;
	constexpr uint32_t COLOUR_GRID = 0x00202830;
	constexpr uint32_t COLOUR_PRICE = 0x00d8dee4;
	constexpr uint32_t COLOUR_LONG = 0x0038c172;
	constexpr uint32_t COLOUR_SHORT = 0x00e05252;
	constexpr uint32_t COLOUR_FLAT = 0x00404850;
	constexpr uint32_t COLOUR_EQUITY = 0x0046b8dd;
	constexpr uint32_t COLOUR_DRAWDOWN = 0x00303a44;
	constexpr uint32_t COLOUR_CURSOR = 0x00606c78;

	constexpr uint32_t COLOUR_MAP_BACKGROUND = 0x00161b20;
	constexpr uint32_t COLOUR_MAP_PRICE = 0x004e5860;
	constexpr uint32_t COLOUR_MAP_SHADE = 0x000c0f12;
	constexpr uint32_t COLOUR_MAP_THUMB = 0x001f2933;
	constexpr uint32_t COLOUR_MAP_EDGE = 0x007d8b99;

	constexpr core::color32 TEXT_HEAD = core::rgb(0xd8, 0xde, 0xe4);
	constexpr core::color32 TEXT_BODY = core::rgb(0x9a, 0xa4, 0xae);
	constexpr core::color32 TEXT_FOOT = core::rgb(0x6a, 0x74, 0x7e);
	constexpr core::color32 TEXT_WARN = core::rgb(0xe0, 0x82, 0x52);

	constexpr int8_t NO_POSITION = -2;

	// Logical pixels above the price pane (two text lines) and below the mini-map.
	constexpr int HEADER_HEIGHT = 44;
	constexpr int FOOTER_HEIGHT = 20;
	// The most bars shown at first.
	constexpr int64_t INITIAL_SPAN = 20000;

	// How the viewer is called; a problem with the command line is drawn in its place.
	constexpr std::string_view USAGE = "the viewer takes [--bars] <file> [--run <dir>]";

	struct pane
	{
		int top = 0;
		int height = 0;
		int bottom() const { return top + height; }
		bool contains(const int y) const { return y >= top && y < bottom(); }
	};

	// The picture the chart is drawn into, one 0x00RRGGBB pixel each.
	struct raster
	{
		std::vector<uint32_t> pixels;
		int width = 0;
		int height = 0;

		void resize(const int w, const int h)
		{
			width = w;
			height = h;
			pixels.assign(static_cast<size_t>(w) * static_cast<size_t>(h), COLOUR_BACKGROUND);
		}

		uint32_t& at(const int x, const int y)
		{
			return pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
		}

		void dot(const int x, const int y, const uint32_t colour)
		{
			if (x < 0 || y < 0 || x >= width || y >= height) return;
			at(x, y) = colour;
		}

		// Spans are clipped before the loop: an off-surface coordinate must cost
		// nothing, not one bounds check per row out to INT_MIN.
		void column(const int x, int y0, int y1, const uint32_t colour)
		{
			if (y0 > y1) std::swap(y0, y1);
			if (x < 0 || x >= width) return;
			y0 = std::max(y0, 0);
			y1 = std::min(y1, height - 1);
			for (int y = y0; y <= y1; y += 1) at(x, y) = colour;
		}

		void fill(int x0, int y0, int x1, int y1, const uint32_t colour)
		{
			x0 = std::max(x0, 0);
			y0 = std::max(y0, 0);
			x1 = std::min(x1, width - 1);
			y1 = std::min(y1, height - 1);
			for (int y = y0; y <= y1; y += 1)
				for (int x = x0; x <= x1; x += 1) at(x, y) = colour;
		}
	};

	// Everything loaded from disk. The viewer holds it and only reads it.
	struct view_model
	{
		bar_series series;
		std::vector<double> equity;   // per bar, NaN where the run had no position
		std::vector<int8_t> position; // per bar, NO_POSITION where absent
		std::string bars_path;
		std::string run_id;
		std::string run_problem; // why --run could not be shown, drawn in the footer
		std::string status;
		bool has_run = false;

		bool loaded() const { return !series.bars.empty(); }
	};

	void load_run(view_model& model, const std::string& directory)
	{
		// A run is drawn against bar times, so there is nothing to line it up with.
		if (model.series.bars.empty()) return;

		const std::string path = directory + "/equity.csv";
		std::ifstream file(path);
		if (!file)
		{
			model.status = "no equity.csv in " + directory;
			model.run_problem = model.status;
			return;
		}

		model.equity.assign(model.series.bars.size(), std::nan(""));
		model.position.assign(model.series.bars.size(), NO_POSITION);

		std::string line;
		std::getline(file, line);
		size_t matched = 0;

		while (std::getline(file, line))
		{
			const std::vector<std::string> cells = split(line, ',');
			if (cells.size() < 6) continue;

			const int64_t time = strtoll(cells[0].c_str(), nullptr, 10);
			const size_t index = bar_index_at_time(model.series, time);
			if (index == model.series.size()) continue;

			const double equity = strtod(cells[5].c_str(), nullptr);
			model.position[index] = static_cast<int8_t>(strtol(cells[2].c_str(), nullptr, 10));
			model.equity[index] = std::isfinite(equity) ? equity : std::nan("");
			matched += 1;
		}

		model.has_run = matched > 0;
		model.run_id = directory;
		if (!model.has_run)
		{
			model.status = "equity.csv did not line up with these bars";
			model.run_problem = "equity.csv in " + directory + " did not line up with these bars";
		}
	}

	void load(view_model& model, const std::span<const std::string> params)
	{
		std::string bars_path = "data/bars/bars.bin";
		std::string run_path;
		std::string problem;

		// A typo must not turn its value into the bar file: `--rn runs\x` once
		// reported "cannot open runs\x - build one with: cli bars ... --out runs\x".
		for (size_t i = 0; i < params.size(); i += 1)
		{
			const std::string_view token = params[i];
			const bool valued = token == "--bars" || token == "--run";
			if (valued && (i + 1 >= params.size() || params[i + 1].starts_with("--")))
				problem = std::string(token) + " needs a value";
			else if (token == "--bars") bars_path = params[++i];
			else if (token == "--run") run_path = params[++i];
			else if (token == "--offscreen") continue;
			else if (token.starts_with("--")) problem = "unknown option " + std::string(token);
			else bars_path = token;
		}

		model.bars_path = bars_path;
		if (!problem.empty())
		{
			model.status = problem + "  -  " + std::string(USAGE);
			return;
		}

		std::string error;
		if (!read_bars(bars_path, model.series, &error))
		{
			model.status = error + "  -  build one with: cli bars --in data/raw --out " + bars_path;
			return;
		}

		model.status = model.series.symbol + "  " + std::to_string(model.series.bars.size()) + " bars";
		if (!run_path.empty()) load_run(model, run_path);
	}

	// The name of one of libdesktop's agent switches (-mcp, -mcp-ui:, -mcp-allow:, -tool:), which the viewer leaves to
	// the agent host, in lower case without the -, -- or / it starts with; empty for any other token.
	std::string agent_switch(std::string_view token)
	{
		if (token.starts_with("--")) token.remove_prefix(2);
		else if (token.starts_with('-') || token.starts_with('/')) token.remove_prefix(1);
		else return {};

		std::string name(token);
		std::ranges::transform(name, name.begin(), [](const char c)
		{ return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
		const bool agent = name == "mcp" || name.starts_with("mcp-ui:") || name.starts_with("mcp-allow:") ||
		                   name.starts_with("tool:");
		return agent ? name : std::string{};
	}

	// The viewer's own arguments: the process's, less its name, the agent switches and a -tool: call's name=value
	// pairs.
	std::vector<std::string> viewer_arguments()
	{
		std::vector<std::string> result;
		bool tool = false;
		const auto arguments = platform::command_line_arguments();

		for (size_t i = 1; i < arguments.size(); i += 1)
		{
			const auto& token = arguments[i];
			if (const auto name = agent_switch(token); !name.empty())
			{
				tool = tool || name.starts_with("tool:");
				continue;
			}
			if (tool && !token.starts_with('-') && token.find('=') != std::string::npos) continue;
			result.push_back(token);
		}

		return result;
	}

	// One column per pixel of the whole series, so dragging the mini-map does
	// not walk hundreds of thousands of bars per frame.
	struct minimap_cache
	{
		int width = 0;
		bool has_run = false;
		std::vector<double> low, high;
		std::vector<int8_t> side;

		bool matches(const int w, const bool run) const { return width == w && has_run == run && w > 0; }
	};

	enum class drag_mode
	{
		none,
		chart,
		minimap
	};

	std::string format_number(const double value, const int decimals)
	{
		char buf[64];
		snprintf(buf, sizeof buf, "%.*f", decimals, value);
		return buf;
	}

	std::string position_name(const int8_t p)
	{
		return p == NO_POSITION ? "-" : (p > 0 ? "long" : (p < 0 ? "short" : "flat"));
	}

	// The chart: price, the run's positions as a band, its equity, and the overview strip under them, over every bar
	// the series has. Drawn as pixels into a picture, presented with render::draw_surface, then labelled - text comes
	// last, or the picture would cover it. It reads the model the application owns, which outlives it.
	class price_chart final : public ui::element
	{
	public:
		explicit price_chart(const view_model& model) : _model(model)
		{
			padding(0);
			margin(0);
			_span = std::min<int64_t>(static_cast<int64_t>(model.series.bars.size()), INITIAL_SPAN);
		}

		int64_t start() const { return _start; }
		int64_t span() const { return _span; }
		int paints() const { return _paints; }
		core::sizei canvas_size() const { return {_canvas.width, _canvas.height}; }
		bool dragging() const { return _dragging != drag_mode::none; }

		// The bars shown: the first, and how many, held to the series and to what the width can show.
		void show(const int64_t start, const int64_t span)
		{
			_start = start;
			_span = span;
			clamp_view();
		}

		// The bar the readout describes: the one under the pointer, or the last shown.
		size_t readout_bar() const
		{
			const auto first = static_cast<size_t>(_start);
			const auto count = static_cast<size_t>(_span);
			const auto width = static_cast<size_t>(std::max(_canvas.width, 1));
			return _cursor_x >= 0 ? std::min(first + count - 1, first + count * static_cast<size_t>(_cursor_x) / width)
			                      : first + count - 1;
		}

		// The line under the title: the readout bar's time and price, the market's conventions for generic data,
		// and the run's position and equity there.
		std::string readout() const
		{
			if (!_model.loaded() || _span <= 0) return {};
			const size_t hovered = readout_bar();
			const auto& series = _model.series;

			std::string line = format_time_ms(series.bars[hovered].time) + "   price " +
			                   format_price(series.bars[hovered].close);
			if (series.generic)
				line += " " + series.market.currency + "   " + series.market.calendar + "   " +
				        series.market.price_basis;

			if (_model.has_run)
			{
				line += "   position " + position_name(_model.position[hovered]);
				if (!std::isnan(_model.equity[hovered]))
					line += "   equity " + format_number(_model.equity[hovered] * 100.0, 3) + "%";
			}

			return line;
		}

		bool key(const platform::key key)
		{
			if (!_model.loaded()) return false;

			switch (key)
			{
			case platform::key::home:
				_start = 0;
				_span = total();
				break;
			case platform::key::left: _start -= _span / 8; break;
			case platform::key::right: _start += _span / 8; break;
			case platform::key::end: _start = total(); break;
			default: return false;
			}

			clamp_view();
			return true;
		}

		// The wheel zooms about the bar under the pointer; with Shift it scrolls, as in most editors.
		bool turn_wheel(const core::pointi loc, const int delta, const bool shift)
		{
			if (!_model.loaded() || _canvas.width <= 0 || delta == 0) return false;

			if (shift)
			{
				_start += delta > 0 ? -_span / 8 : _span / 8;
				clamp_view();
				return true;
			}

			const double anchor = std::clamp(static_cast<double>(loc.x - bounds.left) /
			                                     static_cast<double>(_canvas.width),
			                                 0.0, 1.0);
			const int64_t focus = _start + static_cast<int64_t>(anchor * static_cast<double>(_span));
			const double factor = delta > 0 ? 0.8 : 1.25;

			_span = static_cast<int64_t>(static_cast<double>(_span) * factor);
			clamp_view();
			_start = focus - static_cast<int64_t>(anchor * static_cast<double>(_span));
			clamp_view();
			return true;
		}

		void press(const core::pointi loc)
		{
			const auto local = loc - bounds.top_left();
			_drag_x = local.x;

			if (_map.contains(local.y) && _canvas.width > 0)
			{
				minimap_seek(local.x);
				_dragging = drag_mode::minimap;
			}
			else
			{
				_dragging = drag_mode::chart;
			}

			_drag_start = _start;
		}

		void move(const core::pointi loc)
		{
			const auto local = loc - bounds.top_left();
			_cursor_x = local.x;
			_cursor_y = local.y;
			if (_canvas.width <= 0) return;

			if (_dragging == drag_mode::chart)
			{
				_start = _drag_start + static_cast<int64_t>(_drag_x - local.x) * _span / _canvas.width;
				clamp_view();
			}
			else if (_dragging == drag_mode::minimap)
			{
				_start = _drag_start + static_cast<int64_t>(local.x - _drag_x) * total() / _canvas.width;
				clamp_view();
			}
		}

		void release(const core::pointi loc)
		{
			_dragging = drag_mode::none;
			// Released outside the chart: the pointer has left it.
			const auto local = loc - bounds.top_left();
			if (local.x < 0 || local.y < 0 || local.x >= _canvas.width || local.y >= _canvas.height) leave();
		}

		// The pointer is no longer over the chart: the readout goes back to the last bar shown.
		void leave()
		{
			_dragging = drag_mode::none;
			_cursor_x = -1;
			_cursor_y = -1;
		}

		core::sizei measure(render::measure_context& /*mc*/, const int width_limit) const override
		{
			return {width_limit, 0};
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			bounds = bounds_in;
			_scale = mc.scale_factor > 0.0 ? mc.scale_factor : 1.0;

			const int px = scaled(14);
			if (px != _font_px)
			{
				_font_px = px;
				_font = render::make_font("Consolas, monospace", render::font_desc{.family = {}, .size = px});
			}

			const int width = std::max(bounds.width(), 1);
			const int height = std::max(bounds.height(), 1);
			if (_canvas.width != width || _canvas.height != height) _canvas.resize(width, height);

			clamp_view();
			layout_panes();
			build_minimap();
		}

		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			paint(dc, bounds.offset(offset));
		}

		ui::controller_ptr controller_from_location(ui::element_host& host, core::pointi loc, core::pointi offset,
		                                            ui::hit_test_context& ctx) override;

	private:
		const view_model& _model;
		int64_t _start = 0;
		int64_t _span = 0;
		int _cursor_x = -1;
		int _cursor_y = -1;
		drag_mode _dragging = drag_mode::none;
		int _drag_x = 0;
		int64_t _drag_start = 0;
		double _scale = 1.0;
		render::font_face _font = render::font_face::code;
		int _font_px = 0;
		pane _price, _band, _equity, _map;
		minimap_cache _map_cache;
		// What paint draws into, and how often it has: drawing is const to the tree, not to these.
		mutable raster _canvas;
		mutable core::surface_ptr _picture = std::make_shared<core::surface>();
		mutable int _paints = 0;

		int64_t total() const { return static_cast<int64_t>(_model.series.bars.size()); }
		int scaled(const int value) const { return static_cast<int>(value * _scale + 0.5); }

		void clamp_view()
		{
			const auto all = total();
			if (all == 0) return;

			const int64_t minimum = std::min<int64_t>(all, std::max(64, _canvas.width / 8));
			_span = std::clamp<int64_t>(_span, minimum, all);
			_start = std::clamp<int64_t>(_start, 0, all - _span);
		}

		std::string format_price(const double value) const
		{
			if (!_model.series.generic) return format_number(value, 2);
			char buf[64];
			snprintf(buf, sizeof buf, "%.8g", value);
			return buf;
		}

		void layout_panes()
		{
			const int height = _canvas.height;
			const int header = scaled(HEADER_HEIGHT);
			const int footer = scaled(FOOTER_HEIGHT);
			const int band = scaled(12);
			const int map = scaled(52);
			const int gap = scaled(6);

			// A short window gives up the mini-map before the chart it summarises, and
			// a pane with no room is hidden rather than drawn over its neighbours.
			const int chart = height - header - footer - band - gap * 2;
			_map.height = _model.loaded() && chart - map >= map ? map : 0;
			_map.top = height - footer - _map.height;

			const int usable = std::max(0, _map.top - header - band - gap * 2);
			const bool split = _model.has_run && usable > 0;

			_price.top = header;
			_price.height = split ? usable * 62 / 100 : usable;
			_band.top = _price.bottom() + scaled(2);
			_band.height = split ? band : 0;
			_equity.top = _band.bottom() + gap;
			_equity.height = split ? usable - _price.height : 0;
		}

		// Aggregates the whole series into one column per pixel. Rebuilt only when
		// the width changes, so mini-map dragging stays smooth on a million bars.
		void build_minimap()
		{
			const int width = _canvas.width;
			if (_map_cache.matches(width, _model.has_run) || !_model.loaded()) return;

			const auto columns = static_cast<size_t>(width);
			_map_cache.width = width;
			_map_cache.has_run = _model.has_run;
			_map_cache.low.assign(columns, 0.0);
			_map_cache.high.assign(columns, 0.0);
			_map_cache.side.assign(columns, NO_POSITION);

			const size_t all = _model.series.bars.size();

			for (size_t x = 0; x < columns; x += 1)
			{
				const size_t from = all * x / columns;
				const size_t to = std::max(from + 1, all * (x + 1) / columns);

				double low = 1e300;
				double high = -1e300;
				bool priced = false;
				int longs = 0;
				int shorts = 0;
				int flats = 0;

				for (size_t i = from; i < to && i < all; i += 1)
				{
					const bar& b = _model.series.bars[i];
					if (std::isfinite(b.low) && std::isfinite(b.high))
					{
						low = std::min(low, b.low);
						high = std::max(high, b.high);
						priced = true;
					}

					if (!_model.has_run || _model.position[i] == NO_POSITION) continue;
					if (_model.position[i] > 0) longs += 1;
					else if (_model.position[i] < 0) shorts += 1;
					else flats += 1;
				}

				// NaN marks a column with no finite price, so it is left undrawn.
				_map_cache.low[x] = priced ? low : std::nan("");
				_map_cache.high[x] = priced ? high : std::nan("");

				if (longs + shorts + flats > 0)
				{
					_map_cache.side[x] = longs >= shorts && longs >= flats ? 1 : (shorts >= flats ? -1 : 0);
				}
			}
		}

		// Centres the view on the clicked position in the mini-map.
		void minimap_seek(const int x)
		{
			if (!_model.loaded() || _canvas.width <= 0) return;

			const int64_t centre = static_cast<int64_t>(static_cast<double>(x) / _canvas.width *
			                                            static_cast<double>(total()));
			_start = centre - _span / 2;
			clamp_view();
		}

		void render_minimap() const
		{
			raster& s = _canvas;
			if (_map.height <= 0 || !_model.loaded() || _map_cache.width != s.width) return;

			const int width = s.width;
			const int top = _map.top;
			const int bottom = _map.bottom() - 1;
			const auto at = [](const std::vector<double>& column, const int x)
			{
				return column[static_cast<size_t>(x)];
			};

			s.fill(0, top, width - 1, bottom, COLOUR_MAP_BACKGROUND);

			double low = 1e300;
			double high = -1e300;
			for (int x = 0; x < width; x += 1)
			{
				if (std::isnan(at(_map_cache.low, x))) continue;
				low = std::min(low, at(_map_cache.low, x));
				high = std::max(high, at(_map_cache.high, x));
			}
			if (high < low)
			{
				low = 0.0;
				high = 1.0;
			}
			else if (high <= low) high = low + 1.0;

			const auto all = static_cast<double>(total());
			const int thumb_left = static_cast<int>(static_cast<double>(_start) / all * width);
			const int thumb_right = static_cast<int>(static_cast<double>(_start + _span) / all * width);

			// The viewport reads as a lit window over a dimmed whole.
			s.fill(std::max(0, thumb_left), top, std::min(width - 1, thumb_right), bottom, COLOUR_MAP_THUMB);

			const int inset = scaled(3);
			const int plot_top = top + inset;
			const int plot_bottom = bottom - inset;
			const int plot_height = std::max(1, plot_bottom - plot_top);

			for (int x = 0; x < width; x += 1)
			{
				const bool inside = x >= thumb_left && x <= thumb_right;
				if (!inside) s.dot(x, top, COLOUR_MAP_SHADE);
				if (std::isnan(at(_map_cache.low, x))) continue;

				const int y_high = plot_bottom -
				                   static_cast<int>((at(_map_cache.high, x) - low) / (high - low) * plot_height);
				const int y_low = plot_bottom -
				                  static_cast<int>((at(_map_cache.low, x) - low) / (high - low) * plot_height);

				uint32_t colour = inside ? COLOUR_PRICE : COLOUR_MAP_PRICE;
				const auto side = _map_cache.side[static_cast<size_t>(x)];
				if (side == 1) colour = COLOUR_LONG;
				else if (side == -1) colour = COLOUR_SHORT;

				s.column(x, y_high, y_low, colour);
			}

			s.column(std::max(0, thumb_left), top, bottom, COLOUR_MAP_EDGE);
			s.column(std::min(width - 1, thumb_right), top, bottom, COLOUR_MAP_EDGE);
			for (int x = 0; x < width; x += 1) s.dot(x, top, COLOUR_GRID);
		}

		void draw_label(render::draw_context& dc, const core::recti where, const int x, const int y,
		                const std::string& text, const core::color32 colour) const
		{
			const core::recti line{where.left + x, where.top + y, where.right, where.top + y + scaled(18)};
			dc.draw_text(text, line, _font, render::text_style::single_line, core::color(colour, dc.colors.alpha),
			             core::color(0, 0, 0, 0));
		}

		void present(render::draw_context& dc, const core::recti where) const
		{
			if (_picture->assign(
					core::packed_view(_canvas.pixels.data(), _canvas.width, _canvas.height, core::pixel_format::bgrx8)))
				render::draw_surface(dc, _picture,
				                     {where.left, where.top, where.left + _canvas.width, where.top + _canvas.height},
				                     1.0f, render::texture_sampler::point);
		}

		void paint(render::draw_context& dc, const core::recti where) const
		{
			_paints += 1;
			raster& s = _canvas;
			s.fill(0, 0, s.width - 1, s.height - 1, COLOUR_BACKGROUND);

			if (!_model.loaded() || _span <= 0)
			{
				present(dc, where);
				draw_label(dc, where, scaled(16), scaled(16), "price-app viewer", TEXT_HEAD);
				draw_label(dc, where, scaled(16), scaled(40), _model.status, TEXT_WARN);
				return;
			}

			const pane& price = _price;
			const pane& band = _band;
			const pane& equity = _equity;

			const int width = s.width;
			const auto first = static_cast<size_t>(_start);
			const auto count = static_cast<size_t>(_span);
			const auto columns = static_cast<size_t>(width);

			// One pixel column per screen column, aggregating the bars that fall in it.
			// Non-finite prices are skipped: they have no place on a scale.
			double price_low = 1e300;
			double price_high = -1e300;
			bool priced = false;
			double equity_low = 1e300;
			double equity_high = -1e300;

			for (size_t i = first; i < first + count; i += 1)
			{
				const bar& b = _model.series.bars[i];
				if (std::isfinite(b.low) && std::isfinite(b.high))
				{
					price_low = std::min(price_low, b.low);
					price_high = std::max(price_high, b.high);
					priced = true;
				}

				if (_model.has_run && !std::isnan(_model.equity[i]))
				{
					equity_low = std::min(equity_low, _model.equity[i]);
					equity_high = std::max(equity_high, _model.equity[i]);
				}
			}

			if (!priced)
			{
				price_low = 0.0;
				price_high = 1.0;
			}
			else if (price_high <= price_low) price_high = price_low + 1.0;
			if (equity_high < equity_low)
			{
				equity_low = -0.001;
				equity_high = 0.001;
			}
			else if (equity_high <= equity_low)
			{
				equity_low -= 0.001;
				equity_high += 0.001;
			}

			// Clamped into the pane, so the zero line of an all-negative equity view
			// shades to the pane's edge instead of over the band and the price.
			const auto to_y = [](const double value, const double low, const double high, const pane& p)
			{
				double t = (value - low) / (high - low);
				if (!(t >= 0.0)) t = 0.0;
				else if (t > 1.0) t = 1.0;
				return p.bottom() - 1 - static_cast<int>(t * (p.height - 1));
			};

			if (price.height > 0)
			{
				for (int g = 1; g < 4; g += 1)
				{
					const int y = price.top + price.height * g / 4;
					for (int x = 0; x < width; x += 3) s.dot(x, y, COLOUR_GRID);
				}
			}

			int previous_price_y = -1;
			int previous_equity_y = -1;

			for (size_t x = 0; x < columns; x += 1)
			{
				const int column = static_cast<int>(x);
				// Zoomed in past one bar per pixel, a column still shows the bar it
				// falls in; skipping it would stripe the band and the equity fill.
				const size_t from = first + count * x / columns;
				const size_t to = std::min(first + count, std::max(from + 1, first + count * (x + 1) / columns));

				double low = 1e300;
				double high = -1e300;
				bool column_priced = false;
				double close = std::nan("");
				int longs = 0;
				int shorts = 0;
				int flats = 0;
				double last_equity = std::nan("");

				for (size_t i = from; i < to; i += 1)
				{
					const bar& b = _model.series.bars[i];
					if (std::isfinite(b.low) && std::isfinite(b.high))
					{
						low = std::min(low, b.low);
						high = std::max(high, b.high);
						column_priced = true;
					}
					if (std::isfinite(b.close)) close = b.close;

					if (!_model.has_run) continue;

					if (_model.position[i] == NO_POSITION) continue;
					if (_model.position[i] > 0) longs += 1;
					else if (_model.position[i] < 0) shorts += 1;
					else flats += 1;

					if (!std::isnan(_model.equity[i])) last_equity = _model.equity[i];
				}

				if (price.height > 0)
				{
					if (column_priced)
					{
						const int y_low = to_y(low, price_low, price_high, price);
						const int y_high = to_y(high, price_low, price_high, price);
						s.column(column, y_high, y_low, COLOUR_PRICE);
					}

					if (!std::isnan(close))
					{
						const int y_close = to_y(close, price_low, price_high, price);
						if (previous_price_y >= 0) s.column(column, previous_price_y, y_close, COLOUR_PRICE);
						previous_price_y = y_close;
					}
				}

				if (!_model.has_run || band.height <= 0) continue;

				uint32_t band_colour = COLOUR_BACKGROUND;
				if (longs + shorts + flats > 0)
				{
					band_colour = longs >= shorts && longs >= flats ? COLOUR_LONG
					                                                : (shorts >= flats ? COLOUR_SHORT : COLOUR_FLAT);
				}
				s.column(column, band.top, band.bottom() - 1, band_colour);

				if (std::isnan(last_equity) || equity.height <= 0) continue;

				const int y_equity = to_y(last_equity, equity_low, equity_high, equity);
				const int y_zero = to_y(0.0, equity_low, equity_high, equity);
				s.column(column, std::min(y_equity, y_zero), std::max(y_equity, y_zero), COLOUR_DRAWDOWN);

				if (previous_equity_y >= 0) s.column(column, previous_equity_y, y_equity, COLOUR_EQUITY);
				previous_equity_y = y_equity;
				s.dot(column, y_equity, COLOUR_EQUITY);
			}

			if (_cursor_x >= 0 && _cursor_x < width && !_map.contains(_cursor_y))
			{
				for (int y = price.top; y < _map.top; y += 2) s.dot(_cursor_x, y, COLOUR_CURSOR);
			}

			render_minimap();
			present(dc, where);

			// The live range comes before the path, so a long path cannot cut its numbers
			// short: "bars 0..22855" once read as "bars 0..2285" at the window's edge.
			draw_label(dc, where, scaled(10), scaled(6),
			           _model.series.symbol + "   bars " + std::to_string(first) + ".." +
			               std::to_string(first + count) + " of " + std::to_string(_model.series.bars.size()) + "   " +
			               _model.bars_path,
			           TEXT_HEAD);
			draw_label(dc, where, scaled(10), scaled(24), readout(), TEXT_BODY);

			// A window too short for both text bands keeps the header, not the overlap.
			if (s.height >= scaled(HEADER_HEIGHT + FOOTER_HEIGHT))
			{
				const std::string controls = "drag to pan, wheel zoom, shift-wheel scroll, click the map below";
				const int y = s.height - scaled(18);
				if (_model.has_run)
					draw_label(dc, where, scaled(10), y,
					           "run " + _model.run_id + "   green long, red short, grey flat   " + controls, TEXT_FOOT);
				else if (!_model.run_problem.empty())
					draw_label(dc, where, scaled(10), y, _model.run_problem + "   " + controls, TEXT_WARN);
				else
					draw_label(dc, where, scaled(10), y, "no run loaded - pass --run runs/<id>   " + controls,
					           TEXT_FOOT);
			}
		}
	};

	// The pointer over the chart: a press pans it, or seeks in the mini-map, and a drag carries on from there; a move
	// moves the readout. It refers to the chart, which lets it go before it goes.
	class chart_controller final : public ui::controller
	{
		price_chart& _chart;

	public:
		chart_controller(ui::element_host& host, price_chart& chart, const core::recti where) :
			controller(host, chart, where), _chart(chart)
		{
		}

		platform::cursor cursor() const override
		{
			return _chart.dragging() ? platform::cursor::left_right : platform::cursor::normal;
		}

		bool on_event(const ui::controller_event& event) override
		{
			const bool handled = ui::dispatch(event, [this](const ui::pointer_move_event& e) { _chart.move(e.loc); },
			                                  [this](const ui::pointer_down_event& e) -> bool
			{
				if (e.button != platform::pointer_button::left) return false;
				_chart.press(e.loc);
				return true;
			},
			                                  [this](const ui::double_click_event& e) -> bool
			{
				if (e.button != platform::pointer_button::left) return false;
				_chart.press(e.loc);
				return true;
			}, [this](const ui::pointer_up_event& e) -> bool
			{
				if (e.button != platform::pointer_button::left) return false;
				_chart.release(e.loc);
				return true;
			}, [this](const ui::pointer_leave_event&) { _chart.leave(); });

			if (handled) _host.frame().invalidate();
			return handled;
		}

	protected:
		void released() noexcept override
		{
			_chart.leave();
			_host.frame().invalidate();
		}
	};

	ui::controller_ptr price_chart::controller_from_location(ui::element_host& host, const core::pointi loc,
	                                                         const core::pointi offset, ui::hit_test_context& /*ctx*/)
	{
		const auto where = bounds.offset(offset);
		if (!is_visible() || !where.contains(loc)) return nullptr;
		return std::make_unique<chart_controller>(host, *this, where);
	}

	class viewer final : public ui::shell
	{
	public:
		viewer() : shell(window_options()) {}

		bool parse_command_line(const std::string_view command_line) override
		{
			const auto arguments = viewer_arguments();
			_offscreen = std::ranges::find(arguments, "--offscreen") != arguments.end();
			if (_offscreen)
			{
				initial_options().offscreen = true;
				initial_options().gpu = false;
			}

			load(_model, arguments);

			const bool console = serve_agent(command_line);
			if (agent()) add_agent_tools(*agent());
			return console;
		}

		std::vector<ui::command_ptr> make_menus() override
		{
			_exit_command = command("file_exit", "E&xit", [this] { window().close(); });
			auto file = std::make_shared<ui::command>();
			file->text = "&File";
			file->menu = [exit = _exit_command]
			{
				return std::vector<ui::command_ptr>{exit};
			};

			auto about = command("help_about", "&About", [this]
			{
				ui::show_message_box(window(),
				                     "price-app viewer\nReads bars and position predictions. It never trains and never "
				                     "writes.",
				                     "About price-app");
			});
			auto help = std::make_shared<ui::command>();
			help->text = "&Help";
			help->menu = [about]
			{
				return std::vector<ui::command_ptr>{about};
			};

			return {std::move(file), std::move(help)};
		}

		ui::element_ptr make_content() override { return std::make_unique<price_chart>(_model); }

		bool start(std::string_view /*command_line*/) override
		{
			// Offscreen, it reports what it painted once it has painted, and ends.
			if (_offscreen) platform::set_frame_delay(std::chrono::milliseconds(50));
			return true;
		}

		bool key(const platform::key key, const platform::key_state /*keys*/) override
		{
			auto* const shown = chart();
			if (!shown || !shown->key(key)) return false;
			frame().invalidate();
			return true;
		}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch_or(event, [this](const ui::frame_event& e) { return shell::on_event(e); },
			                       [this, &event](const ui::wheel_event& e) -> bool
			{
				auto* const shown = chart();
				if (e.axis != platform::wheel_axis::vertical || !shown || !shown->bounds.contains(e.loc) ||
				    !shown->turn_wheel(e.loc, e.delta, e.keys.shift))
					return shell::on_event(event);
				frame().invalidate();
				return true;
			});
		}

		void frame_tick() override
		{
			const auto* const shown = chart();
			if (!_offscreen || _reported || !shown) return;

			// Offscreen check: report what was painted, then leave. A window that never paints fails.
			_ticks += 1;
			if (shown->paints() == 0 && _ticks < 200) return;
			_reported = true;
			const auto size = shown->canvas_size();
			platform::write_stdout(
				std::format("{} paints  {}x{}  {}\n", shown->paints(), size.cx, size.cy, _model.status));
			quit(shown->paints() > 0 ? 0 : 1);
		}

		void final_exit() override
		{
			if (_offscreen) platform::set_frame_delay(std::chrono::milliseconds(0));
			shell::final_exit();
		}

		// agent_app

		core::mcp::server_info agent_info() override
		{
			return {
				.name = "price-app",
				.version = "1.0.0",
				.instructions =
					"price-app's viewer shows a bar series - price, the positions a walk-forward run took as a band "
					"and its equity - read-only. ui_state says what it shows: the instrument, the bars in view and the "
					"readout of the bar under the pointer, or of the last shown. chart_series describes what is "
					"loaded, chart_bars reads bars with the run's position and equity, and chart_view shows a range "
					"of bars. Home shows every bar; the wheel zooms, Shift with it scrolls, and a drag pans."};
		}

		std::vector<std::pair<std::string, std::string>> agent_help() override
		{
			return {
				{"overview",
			     "The price-app viewer over MCP. It is started with the bars to show and, optionally, a run: "
			     "app --bars data/bars/X.bin --run runs/<id>; it never trains, and writes no bars or runs.\n"
			     "- ui_state: the instrument, the bars shown (first, count, times), the readout line and any problem "
			     "loading.\n"
			     "- chart_series: what is loaded - symbol, interval, format, market conventions for generic data, the "
			     "run and how many of its rows lined up.\n"
			     "- chart_bars: bars from index start, count of them (at most 1000): time, OHLC, volume and, with a "
			     "run, the position (-1 short, 0 flat, 1 long) and equity.\n"
			     "- chart_view: shows count bars from index start, or every bar with all=true.\n"
			     "- Keys: Home shows every bar, End the last, Left and Right move by an eighth. ui_input drags to pan "
			     "and turns the wheel to zoom about the pointer."},
			};
		}

		std::vector<ui::agent_command> agent_commands() override
		{
			auto commands = shell::agent_commands();
			for (auto& c : commands)
			{
				if (c.command != _exit_command) continue;
				// Exit stays the watching user's way to close the window.
				c.need = ui::agent_tier::refused;
				c.why = "ends the session: close the session's input instead";
				c.user_may_run = true;
			}
			return commands;
		}

		std::string agent_view(core::json::writer& json, const size_t /*listed*/) override
		{
			const auto* const shown = chart();
			const auto& series = _model.series;
			json.text("bars_path", _model.bars_path).text("status", _model.status);

			if (!_model.loaded())
			{
				json.boolean("loaded", false);
				return "Nothing loaded: " + _model.status;
			}

			json.boolean("loaded", true)
				.text("symbol", series.symbol)
				.integer("bars", static_cast<int64_t>(series.size()));
			std::string text = std::format("{}  {} bars from {}", series.symbol, series.size(), _model.bars_path);
			if (shown)
			{
				const auto first = shown->start();
				const auto count = shown->span();
				json.key("shown")
					.object()
					.integer("start", first)
					.integer("count", count)
					.text("from", format_time_ms(series.bars[static_cast<size_t>(first)].time))
					.text("to", format_time_ms(series.bars[static_cast<size_t>(first + count - 1)].time))
					.end_object()
					.text("readout", shown->readout());
				text += std::format("\nShowing bars {}..{}, {} to {}\n{}", first, first + count,
				                    format_time_ms(series.bars[static_cast<size_t>(first)].time),
				                    format_time_ms(series.bars[static_cast<size_t>(first + count - 1)].time),
				                    shown->readout());
			}
			if (_model.has_run)
			{
				json.text("run", _model.run_id);
				text += "\nRun " + _model.run_id;
			}
			else if (!_model.run_problem.empty())
			{
				json.text("run_problem", _model.run_problem);
				text += "\n" + _model.run_problem;
			}
			return text;
		}

		bool agent_describe(const ui::element& e, ui::agent_element& description) override
		{
			if (&e != chart()) return false;
			// An area, only pointed into: a drag pans it and the wheel zooms it.
			description.parts = std::vector<core::recti>{};
			return true;
		}

	private:
		view_model _model;
		bool _offscreen = false;
		bool _reported = false;
		int _ticks = 0;
		ui::command_ptr _exit_command;
		// Declared last, so guarded command callbacks disarm before the application's state goes.
		platform::ui_scope _scope;

		static ui::shell_options window_options()
		{
			ui::shell_options options;
			options.title = "price-app viewer";
			options.client_size = {1400, 900};
			options.minimum_client = {480, 320};
			options.gpu = true;
			// The viewer reads; it keeps no place on the desktop either.
			options.remember_placement = false;
			options.colors = render::color_style{.background = core::rgb(0x10, 0x14, 0x18),
			                                     .foreground = TEXT_HEAD,
			                                     .selected = core::rgb(0x46, 0xb8, 0xdd)};
			return options;
		}

		// The content, which is the chart: null before init has made it and once final_exit has let it go.
		price_chart* chart() const { return static_cast<price_chart*>(content()); }

		// A command and its id, which names it to agents and tests.
		ui::command_ptr command(const std::string_view id, const std::string_view text, std::function<void()> invoke)
		{
			auto result = std::make_shared<ui::command>();
			result->id = id;
			result->text = text;
			result->invoke = _scope.guard(std::move(invoke));
			return result;
		}

		static void bar_json(core::json::writer& json, const view_model& model, const size_t i)
		{
			const bar& b = model.series.bars[i];
			json.object()
				.integer("index", static_cast<int64_t>(i))
				.integer("time_ms", b.time)
				.text("time", format_time_ms(b.time))
				.number("open", b.open)
				.number("high", b.high)
				.number("low", b.low)
				.number("close", b.close);
			if (!model.series.generic || model.series.market.volume_available) json.number("volume", b.volume);
			if (model.has_run)
			{
				json.integer("position", model.position[i] == NO_POSITION ? 0 : model.position[i])
					.boolean("in_run", model.position[i] != NO_POSITION);
				if (!std::isnan(model.equity[i])) json.number("equity", model.equity[i]);
			}
			json.end_object();
		}

		void add_agent_tools(ui::agent_host& host)
		{
			{
				core::mcp::tool t;
				t.name = "chart_series";
				t.title = "Describe the loaded bars and run";
				t.description =
					"What the viewer has loaded: the bar file, symbol, interval, bar count, format (SPQB v1 Binance "
					"reproduction or v2 generic), first and last bar times, the market conventions of generic data "
					"(currency, calendar, price basis, whether volume is available), and the run - its directory and "
					"how many bars its equity.csv lined up with - or why there is none.";
				t.annotations.read_only = true;
				t.annotations.idempotent = true;
				t.handler = [this](const core::mcp::call_ptr& call)
				{
					const auto& series = _model.series;
					core::json::writer json;
					json.object().text("bars_path", _model.bars_path).text("status", _model.status);
					std::string text = _model.status;
					if (_model.loaded())
					{
						json.text("symbol", series.symbol)
							.integer("interval_ms", series.interval_ms)
							.integer("bars", static_cast<int64_t>(series.size()))
							.text("format", bar_format_name(series))
							.text("first", format_time_ms(series.bars.front().time))
							.text("last", format_time_ms(series.bars.back().time));
						text = std::format("{}: {} bars of {} ms, {} to {} ({})", series.symbol, series.size(),
						                   series.interval_ms, format_time_ms(series.bars.front().time),
						                   format_time_ms(series.bars.back().time), bar_format_name(series));
						if (series.generic)
						{
							json.text("currency", series.market.currency)
								.text("calendar", series.market.calendar)
								.text("price_basis", series.market.price_basis)
								.text("source", series.market.source)
								.boolean("volume_available", series.market.volume_available);
							text += std::format("; {} {} {}", series.market.currency, series.market.calendar,
							                    series.market.price_basis);
						}
					}
					if (_model.has_run)
					{
						const auto matched = std::ranges::count_if(_model.position,
						                                           [](const int8_t p) { return p != NO_POSITION; });
						json.text("run", _model.run_id).integer("run_bars", static_cast<int64_t>(matched));
						text += std::format("\nRun {}: {} bars lined up", _model.run_id, matched);
					}
					else if (!_model.run_problem.empty())
					{
						json.text("run_problem", _model.run_problem);
						text += "\n" + _model.run_problem;
					}
					json.end_object();
					call->finish(core::mcp::structured_result(std::move(text), json.str()));
				};
				host.add(std::move(t), ui::agent_tier::read, false);
			}

			{
				core::mcp::tool t;
				t.name = "chart_bars";
				t.title = "Read bars with the run's positions";
				t.description =
					"Reads count bars (default 20, at most 1000) from index start (default: the first bar shown, or "
					"0 without a window): index, time, open, high, low, close, volume where the data has it and, "
					"with a run, the position (-1 short, 0 flat, 1 long; in_run false where the run had none) and "
					"cumulative net log equity.";
				t.input_schema =
					R"json({"type":"object","properties":{"start":{"type":"integer","minimum":0,"description":"Index of the first bar"},"count":{"type":"integer","minimum":1,"maximum":1000,"description":"How many bars (default 20)"}},"additionalProperties":false})json";
				t.annotations.read_only = true;
				t.annotations.idempotent = true;
				t.handler = [this](const core::mcp::call_ptr& call)
				{
					if (!_model.loaded())
					{
						call->finish(core::mcp::tool_result::error("No bars are loaded: " + _model.status));
						return;
					}
					const auto* const shown = chart();
					const size_t all = _model.series.size();
					const auto start = static_cast<size_t>(
						call->number("start").value_or(shown ? static_cast<double>(shown->start()) : 0.0));
					const auto count = static_cast<size_t>(call->number("count").value_or(20.0));
					if (start >= all)
					{
						call->finish(core::mcp::tool_result::error(
							std::format("start {} is past the last bar, {}", start, all - 1)));
						return;
					}
					const size_t end = std::min(all, start + count);
					core::json::writer json;
					json.object()
						.integer("start", static_cast<int64_t>(start))
						.integer("count", static_cast<int64_t>(end - start))
						.key("bars")
						.array();
					std::string text = std::format("{} bars {}..{}:", _model.series.symbol, start, end);
					for (size_t i = start; i < end; i += 1)
					{
						bar_json(json, _model, i);
						const bar& b = _model.series.bars[i];
						text += std::format("\n  {} {}  o {:.8g} h {:.8g} l {:.8g} c {:.8g}", i, format_time_ms(b.time),
						                    b.open, b.high, b.low, b.close);
						if (_model.has_run) text += "  " + position_name(_model.position[i]);
					}
					json.end_array().end_object();
					call->finish(core::mcp::structured_result(std::move(text), json.str()));
				};
				host.add(std::move(t), ui::agent_tier::read, false);
			}

			{
				core::mcp::tool t;
				t.name = "chart_view";
				t.title = "Show a range of bars";
				t.description =
					"Shows count bars from index start, or every bar with all=true, as panning and zooming would - held "
					"to the series and to the fewest the window's width shows - and answers what the window then shows.";
				t.input_schema =
					R"json({"type":"object","properties":{"start":{"type":"integer","minimum":0,"description":"Index of the first bar to show"},"count":{"type":"integer","minimum":1,"description":"How many bars to show"},"all":{"type":"boolean","description":"Show every bar"}},"additionalProperties":false})json";
				t.annotations.idempotent = true;
				t.handler = [this](const core::mcp::call_ptr& call)
				{
					auto* const shown = chart();
					if (!shown || !_model.loaded())
					{
						call->finish(core::mcp::tool_result::error("No bars are shown: " + _model.status));
						return;
					}
					if (call->flag("all", false)) shown->show(0, static_cast<int64_t>(_model.series.size()));
					else
						shown->show(static_cast<int64_t>(
										call->number("start").value_or(static_cast<double>(shown->start()))),
						            static_cast<int64_t>(
										call->number("count").value_or(static_cast<double>(shown->span()))));
					frame().invalidate();
					core::json::writer json;
					json.object();
					auto text = agent_view(json, 0);
					json.end_object();
					call->finish(core::mcp::structured_result(std::move(text), json.str()));
				};
				host.add(std::move(t), ui::agent_tier::read, true);
			}
		}
	};
}

int main(const int argc, char** argv)
{
	return ui::run<viewer>("price-app", argc, argv);
}

/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file station_gui.cpp The GUI for stations. */

#include "stdafx.h"
#include "debug.h"
#include "gui.h"
#include "querystring_gui.h"
#include "textbuf_gui.h"
#include "company_func.h"
#include "command_func.h"
#include "error.h"
#include "vehicle_gui.h"
#include "cargotype.h"
#include "station_gui.h"
#include "strings_func.h"
#include "string_func.h"
#include "window_func.h"
#include "viewport_func.h"
#include "dropdown_type.h"
#include "dropdown_func.h"
#include "station_base.h"
#include "station_cmd.h"
#include "waypoint_base.h"
#include "tilehighlight_func.h"
#include "company_base.h"
#include "sortlist_type.h"
#include "core/geometry_func.hpp"
#include "vehiclelist.h"
#include "vehicle_base.h"
#include "sound_func.h"
#include "town.h"
#include "linkgraph/linkgraph.h"
#include "zoom_func.h"
#include "departures_gui.h"
#include "graph_gui.h"
#include "zoning.h"
#include "newgrf_debug.h"
#include "roadveh.h"
#include "cheat_func.h"
#include "newgrf_callbacks.h"
#include "newgrf_cargo.h"
#include "r3r_dispatch_program_gui.h"
#include "r3r_schedule_gui.h"
#include "core/format.hpp"
#include "3rdparty/robin_hood/robin_hood.h"

#include "widgets/misc_widget.h"
#include "widgets/station_widget.h"
#include "widgets/misc_widget.h"

#include "table/strings.h"

#include "dropdown_common_type.h"

#include <set>
#include <vector>

#include "safeguards.h"


enum StationRatingTooltipMode {
	SRTM_OFF,
	SRTM_SIMPLE,
	SRTM_DETAILED,
};

struct StationTypeFilter
{
	using StationType = Station;

	static bool IsValidID(StationID id) { return Station::IsValidID(id); }
	static bool IsValidBaseStation(const BaseStation *st) { return Station::IsExpected(st); }
	static bool IsAcceptableWaypointTile(TileIndex) { return false; }
	static constexpr bool IsWaypoint() { return false; }
};

template <bool ROAD, TileType TILE_TYPE>
struct GenericWaypointTypeFilter
{
	using StationType = Waypoint;

	static bool IsValidID(StationID id) { return Waypoint::IsValidID(id) && HasBit(Waypoint::Get(id)->waypoint_flags, WPF_ROAD) == ROAD; }
	static bool IsValidBaseStation(const BaseStation *st) { return Waypoint::IsExpected(st) && HasBit(Waypoint::From(st)->waypoint_flags, WPF_ROAD) == ROAD; }
	static bool IsAcceptableWaypointTile(TileIndex tile) { return IsTileType(tile, TILE_TYPE); }
	static constexpr bool IsWaypoint() { return true; }
};
using RailWaypointTypeFilter = GenericWaypointTypeFilter<false, TileType::Railway>;
using RoadWaypointTypeFilter = GenericWaypointTypeFilter<true, TileType::Road>;

/**
 * Calculates and draws the accepted or supplied cargo around the selected tile(s)
 * @param r Rect where the string is to be drawn.
 * @param sct which type of cargo is to be displayed (passengers/non-passengers)
 * @param rad radius around selected tile(s) to be searched
 * @param supplies if supplied cargoes should be drawn, else accepted cargoes
 * @return Returns the y value below the string that was drawn
 */
int DrawStationCoverageAreaText(const Rect &r, StationCoverageType sct, int rad, bool supplies)
{
	TileIndex tile = TileVirtXY(_thd.pos.x, _thd.pos.y);
	CargoTypes cargo_mask{};
	if (_thd.drawstyle == HT_RECT && tile < Map::Size()) {
		CargoArray cargoes{};
		if (supplies) {
			cargoes = GetProductionAroundTiles(tile, _thd.size.x / TILE_SIZE, _thd.size.y / TILE_SIZE, rad);
		} else {
			cargoes = GetAcceptanceAroundTiles(tile, _thd.size.x / TILE_SIZE, _thd.size.y / TILE_SIZE, rad).first;
		}

		/* Convert cargo counts to a set of cargo bits, and draw the result. */
		for (CargoType cargo : EnumRange(NUM_CARGO)) {
			switch (sct) {
				case SCT_PASSENGERS_ONLY: if (!IsCargoInClass(cargo, CargoClass::Passengers)) continue; break;
				case SCT_NON_PASSENGERS_ONLY: if (IsCargoInClass(cargo, CargoClass::Passengers)) continue; break;
				case SCT_ALL: break;
				default: NOT_REACHED();
			}
			if (cargoes[cargo] >= (supplies ? 1U : 8U)) cargo_mask.Set(cargo);
		}
	}
	return DrawStringMultiLine(r, GetString(supplies ? STR_STATION_BUILD_SUPPLIES_CARGO : STR_STATION_BUILD_ACCEPTS_CARGO, cargo_mask));
}

/**
 * Find stations adjacent to the current tile highlight area, so that existing coverage
 * area can be drawn.
 */
template <typename T>
void FindStationsAroundSelection()
{
	/* With distant join we don't know which station will be selected, so don't show any */
	if (_ctrl_pressed) {
		SetViewportCatchmentSpecializedStation<typename T::StationType>(nullptr, true);
		return;
	}

	/* Tile area for TileHighlightData */
	TileArea location(TileVirtXY(_thd.pos.x, _thd.pos.y), _thd.size.x / TILE_SIZE - 1, _thd.size.y / TILE_SIZE - 1);

	/* If the current tile is already a station, then it must be the nearest station. */
	if (IsTileType(location.tile, TileType::Station) && GetTileOwner(location.tile) == _local_company) {
		typename T::StationType *st = T::StationType::GetByTile(location.tile);
		if (st != nullptr && T::IsValidBaseStation(st)) {
			SetViewportCatchmentSpecializedStation<typename T::StationType>(st, true);
			return;
		}
	}

	/* Extended area by one tile */
	uint x = TileX(location.tile);
	uint y = TileY(location.tile);

	/* Waypoints can only be built on existing rail/road tiles, so don't extend area if not highlighting a rail tile. */
	int max_c = T::IsWaypoint() && !T::IsAcceptableWaypointTile(location.tile) ? 0 : 1;
	TileArea ta(TileXY(std::max<int>(0, x - max_c), std::max<int>(0, y - max_c)), TileXY(std::min<int>(Map::MaxX(), x + location.w + max_c), std::min<int>(Map::MaxY(), y + location.h + max_c)));

	typename T::StationType *adjacent = nullptr;

	/* Direct loop instead of ForAllStationsAroundTiles as we are not interested in catchment area */
	for (TileIndex tile : ta) {
		if (IsTileType(tile, TileType::Station) && GetTileOwner(tile) == _local_company) {
			typename T::StationType *st = T::StationType::GetByTile(tile);
			if (st == nullptr || !T::IsValidBaseStation(st)) continue;
			if (adjacent != nullptr && st != adjacent) {
				/* Multiple nearby, distant join is required. */
				adjacent = nullptr;
				break;
			}
			adjacent = st;
		}
	}
	SetViewportCatchmentSpecializedStation<typename T::StationType>(adjacent, true);
}

/**
 * Check whether we need to redraw the station coverage text.
 * If it is needed actually make the window for redrawing.
 * @param w the window to check.
 */
void CheckRedrawStationCoverage(Window *w)
{
	/* Test if ctrl state changed */
	static bool _last_ctrl_pressed;
	if (_ctrl_pressed != _last_ctrl_pressed) {
		_thd.dirty = 0xff;
		_last_ctrl_pressed = _ctrl_pressed;
	}

	if (_thd.dirty & 1) {
		_thd.dirty &= ~1;
		w->SetDirty();

		if (_settings_client.gui.station_show_coverage && _thd.drawstyle == HT_RECT) {
			FindStationsAroundSelection<StationTypeFilter>();
		}
	}
}

bool CheckRedrawWaypointCoverageCommon(Window *w)
{
	/* Test if ctrl state changed */
	static bool _last_ctrl_pressed;
	if (_ctrl_pressed != _last_ctrl_pressed) {
		_thd.dirty = 0xff;
		_last_ctrl_pressed = _ctrl_pressed;
	}

	if (_thd.dirty & 1) {
		_thd.dirty &= ~1;
		w->SetDirty();

		if (_thd.drawstyle == HT_RECT) {
			return true;
		}
	}

	return false;
}

void CheckRedrawRailWaypointCoverage(Window *w)
{
	if (CheckRedrawWaypointCoverageCommon(w)) FindStationsAroundSelection<RailWaypointTypeFilter>();
}

void CheckRedrawRoadWaypointCoverage(Window *w)
{
	if (CheckRedrawWaypointCoverageCommon(w)) FindStationsAroundSelection<RoadWaypointTypeFilter>();
}

/**
 * Draw small boxes of cargo amount and ratings data at the given
 * coordinates. If amount exceeds 576 units, it is shown 'full', same
 * goes for the rating: at above 90% orso (224) it is also 'full'
 *
 * @param left   left most coordinate to draw the box at
 * @param right  right most coordinate to draw the box at
 * @param y      coordinate to draw the box at
 * @param cargo  Cargo type
 * @param amount Cargo amount
 * @param rating ratings data for that particular cargo
 */
static void StationsWndShowStationRating(int left, int right, int y, CargoType cargo, uint amount, uint8_t rating)
{
	static const uint units_full  = 576; ///< number of units to show station as 'full'
	static const uint rating_full = 224; ///< rating needed so it is shown as 'full'

	const CargoSpec *cs = CargoSpec::Get(cargo);
	if (!cs->IsValid()) return;

	int padding = ScaleGUITrad(1);
	int width = right - left;
	PixelColour colour = cs->rating_colour;
	TextColour tc = GetContrastColour(colour);
	uint w = std::min(amount + 5, units_full) * width / units_full;

	int height = GetCharacterHeight(FontSize::Small) + padding - 1;

	if (amount > 30) {
		/* Draw total cargo (limited) on station */
		GfxFillRect(left, y, left + w - 1, y + height, colour);
	} else {
		/* Draw a (scaled) one pixel-wide bar of additional cargo meter, useful
		 * for stations with only a small amount (<=30) */
		uint rest = ScaleGUITrad(amount) / 5;
		if (rest != 0) {
			GfxFillRect(left, y + height - rest, left + padding - 1, y + height, colour);
		}
	}

	DrawString(left + padding, right, y, cs->abbrev, tc, {AlignmentH::Centre, AlignmentV::Middle}, false, FontSize::Small);

	/* Draw green/red ratings bar (fits under the waiting bar) */
	y += height + padding + 1;
	GfxFillRect(left + padding, y, right - padding - 1, y + padding - 1, PC_RED);
	w = std::min<uint>(rating, rating_full) * (width - padding - padding) / rating_full;
	if (w != 0) GfxFillRect(left + padding, y, left + w - 1, y + padding - 1, PC_GREEN);
}

typedef GUIList<const Station*, const CargoTypes &> GUIStationList;

/**
 * The list of stations per company.
 */
class CompanyStationsWindow : public Window {
protected:
	/** Runtime saved values. */
	struct FilterState {
		Listing last_sorting;
		StationFacilities facilities; ///< types of stations of interest
		bool include_no_rating; ///< Whether we should include stations with no cargo rating.
		CargoTypes cargoes; ///< bitmap of cargo types to include
	};

	static inline FilterState initial_state = {
		{false, 0},
		{StationFacility::Train, StationFacility::TruckStop, StationFacility::BusStop, StationFacility::Airport, StationFacility::Dock},
		true,
		ALL_CARGOTYPES,
	};

	/** Strings describing how stations are sorted. */
	static inline const StringID sorter_names[] = {
		STR_SORT_BY_NAME,
		STR_SORT_BY_FACILITY,
		STR_SORT_BY_WAITING_TOTAL,
		STR_SORT_BY_WAITING_AVAILABLE,
		STR_SORT_BY_RATING_MAX,
		STR_SORT_BY_RATING_MIN,
		STR_SORT_BY_VEHICLES_CALLING,
	};
	static const std::initializer_list<GUIStationList::SortFunction * const> sorter_funcs; ///< Functions to sort stations.

	static robin_hood::unordered_flat_map<StationID, uint> station_vehicle_calling_counts;

	StringFilter string_filter{}; ///< Filter for name
	QueryString name_editbox; ///< Filter editbox

	FilterState filter{};
	GUIStationList stations{filter.cargoes};
	Scrollbar *vscroll = nullptr;
	uint rating_width = 0;
	bool filter_expanded = false;
	std::array<uint16_t, NUM_CARGO> stations_per_cargo_type{}; ///< Number of stations with a rating for each cargo type.
	uint16_t stations_per_cargo_type_no_rating = 0; ///< Number of stations without a rating.

	/**
	 * (Re)Build station list
	 *
	 * @param owner company whose stations are to be in list
	 */
	void BuildStationsList(const Owner owner)
	{
		if (!this->stations.NeedRebuild()) return;

		Debug(misc, 3, "Building station list for company {}", owner);

		this->stations.clear();
		this->stations_per_cargo_type.fill(0);
		this->stations_per_cargo_type_no_rating = 0;

		for (const Station *st : Station::Iterate()) {
			if (this->filter.facilities.Any(st->facilities)) { // only stations with selected facilities
				if (st->owner == owner || (st->owner == OWNER_NONE && HasStationInUse(st->index, true, owner))) {
					this->string_filter.ResetState();
					this->string_filter.AddLine(st->GetCachedName());
					if (!this->string_filter.GetState()) continue;

					bool has_rating = false;
					/* Add to the station/cargo counts. */
					for (CargoType cargo : EnumRange(NUM_CARGO)) {
						if (st->goods[cargo].HasRating()) this->stations_per_cargo_type[cargo]++;
					}
					for (CargoType cargo : EnumRange(NUM_CARGO)) {
						if (st->goods[cargo].HasRating()) {
							has_rating = true;
							if (this->filter.cargoes.Test(cargo)) {
								this->stations.push_back(st);
								break;
							}
						}
					}
					/* Stations with no cargo rating. */
					if (!has_rating) {
						if (this->filter.include_no_rating) this->stations.push_back(st);
						this->stations_per_cargo_type_no_rating++;
					}
				}
			}
		}

		this->stations.RebuildDone();

		this->vscroll->SetCount(this->stations.size()); // Update the scrollbar
	}

	/** Sort stations by their name. @copydoc GUIList::SorterWithFilter */
	static bool StationNameSorter(const Station * const &a, const Station * const &b, [[maybe_unused]] const CargoTypes &filter)
	{
		int r = StrNaturalCompare(a->GetCachedName(), b->GetCachedName()); // Sort by name (natural sorting).
		if (r == 0) return a->index < b->index;
		return r < 0;
	}

	/** Sort stations by their type. @copydoc GUIList::SorterWithFilter */
	static bool StationTypeSorter(const Station * const &a, const Station * const &b, [[maybe_unused]] const CargoTypes &filter)
	{
		return a->facilities < b->facilities;
	}

	/** Sort stations by their waiting cargo. @copydoc GUIList::SorterWithFilter */
	static bool StationWaitingTotalSorter(const Station * const &a, const Station * const &b, const CargoTypes &filter)
	{
		int diff = 0;

		for (CargoType cargo : filter) {
			diff += a->goods[cargo].CargoTotalCount() - b->goods[cargo].CargoTotalCount();
		}

		return diff < 0;
	}

	/** Sort stations by their available waiting cargo. @copydoc GUIList::SorterWithFilter */
	static bool StationWaitingAvailableSorter(const Station * const &a, const Station * const &b, const CargoTypes &filter)
	{
		int diff = 0;

		for (CargoType cargo : filter) {
			diff += a->goods[cargo].CargoAvailableCount() - b->goods[cargo].CargoAvailableCount();
		}

		return diff < 0;
	}

	/** Sort stations by their rating. @copydoc GUIList::SorterWithFilter */
	static bool StationRatingMaxSorter(const Station * const &a, const Station * const &b, const CargoTypes &filter)
	{
		uint8_t maxr1 = 0;
		uint8_t maxr2 = 0;

		for (CargoType cargo : filter) {
			if (a->goods[cargo].HasRating()) maxr1 = std::max(maxr1, a->goods[cargo].rating);
			if (b->goods[cargo].HasRating()) maxr2 = std::max(maxr2, b->goods[cargo].rating);
		}

		return maxr1 < maxr2;
	}

	/** Sort stations by their rating. @copydoc GUIList::SorterWithFilter */
	static bool StationRatingMinSorter(const Station * const &a, const Station * const &b, const CargoTypes &filter)
	{
		uint8_t minr1 = 255;
		uint8_t minr2 = 255;

		for (CargoType cargo : filter) {
			if (a->goods[cargo].HasRating()) minr1 = std::min(minr1, a->goods[cargo].rating);
			if (b->goods[cargo].HasRating()) minr2 = std::min(minr2, b->goods[cargo].rating);
		}

		return minr1 > minr2;
	}

	static void PrepareStationVehiclesCallingSorter(StationFacilities facilities)
	{
		station_vehicle_calling_counts.clear();

		auto can_vehicle_use_facility = [&](const Vehicle *v) -> bool {
			/* R3R (第 417 轮 无主排程): a loose schedule has no vehicle to ask. */
			if (v == nullptr) return false;
			switch (v->type) {
				case VehicleType::Train:
					return facilities.Test(StationFacility::Train);

				case VehicleType::Road:
					return facilities.Test(RoadVehicle::From(v)->IsBus() ? StationFacility::BusStop : StationFacility::TruckStop);

				case VehicleType::Aircraft:
					return facilities.Test(StationFacility::Airport);

				case VehicleType::Ship:
					return facilities.Test(StationFacility::Dock);

				default:
					return false;
			}
		};

		robin_hood::unordered_flat_set<StationID> seen_stations;
		for (const OrderList *l : OrderList::Iterate()) {
			if (facilities != StationFacilities{ StationFacility::Train, StationFacility::TruckStop, StationFacility::BusStop, StationFacility::Airport, StationFacility::Dock }) {
				if (!can_vehicle_use_facility(l->GetFirstSharedVehicle())) continue;
			}

			seen_stations.clear();
			for (const Order *order : l->Orders()) {
				if (order->IsType(OT_GOTO_STATION) || order->IsType(OT_IMPLICIT)) {
					seen_stations.insert(order->GetDestination().ToStationID());
				}
			}
			if (!seen_stations.empty()) {
				uint vehicles = l->GetNumVehicles();
				for (StationID id : seen_stations) {
					station_vehicle_calling_counts[id] += vehicles;
				}
			}
		}
	}

	/** Sort stations by the number of vehicles calling */
	static bool StationVehiclesCallingSorter(const Station * const &a, const Station * const &b, const CargoTypes &)
	{
		auto get_count = [](const Station * const &st) {
			auto iter = station_vehicle_calling_counts.find(st->index);
			return iter != station_vehicle_calling_counts.end() ? iter->second : 0;
		};

		return get_count(a) < get_count(b);
	}

	/** Sort the stations list */
	void SortStationsList()
	{
		if (this->sorter_funcs.begin()[this->stations.SortType()] == &StationVehiclesCallingSorter && this->stations.WouldSort()) {
			PrepareStationVehiclesCallingSorter(this->filter.facilities);
		}
		if (!this->stations.Sort()) return;

		/* Set the modified widget dirty */
		this->SetWidgetDirty(WID_STL_LIST);
	}

public:
	CompanyStationsWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc), name_editbox(MAX_LENGTH_STATION_NAME_CHARS * MAX_CHAR_LENGTH, MAX_LENGTH_STATION_NAME_CHARS)
	{
		this->invalidation_policy = WindowInvalidationPolicy::NoQueue;

		/* Load initial filter state. */
		this->filter = CompanyStationsWindow::initial_state;
		if (this->filter.cargoes == ALL_CARGOTYPES) this->filter.cargoes = _cargo_mask;

		this->stations.SetListing(this->filter.last_sorting);
		this->stations.SetSortFuncs(CompanyStationsWindow::sorter_funcs);
		this->stations.ForceRebuild();
		this->stations.NeedResort();
		this->SortStationsList();

		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_STL_SCROLLBAR);
		this->FinishInitNested(window_number);
		this->owner = (Owner)this->window_number;

		this->querystrings[WID_STL_FILTER] = &this->name_editbox;
		this->name_editbox.cancel_button = QueryString::ACTION_CLEAR;

		if (this->filter.cargoes == ALL_CARGOTYPES) this->filter.cargoes = _cargo_mask;

		for (StationFacility facil : this->filter.facilities.IterateSetBits()) {
			this->LowerWidget(WID_STL_TRAIN + to_underlying(facil));
		}

		this->GetWidget<NWidgetCore>(WID_STL_SORTDROPBTN)->SetString(CompanyStationsWindow::sorter_names[this->stations.SortType()]);
	}

	void Close(int data = 0) override
	{
		/* Save filter state. */
		this->filter.last_sorting = this->stations.GetListing();
		CompanyStationsWindow::initial_state = this->filter;
		this->Window::Close(data);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_STL_SORTBY: {
				Dimension d = GetStringBoundingBox(this->GetWidget<NWidgetCore>(widget)->GetString());
				d.width += padding.width + Window::SortButtonWidth() * 2; // Doubled since the string is centred and it also looks better.
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_STL_SORTDROPBTN: {
				Dimension d = GetStringListBoundingBox(CompanyStationsWindow::sorter_names);
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_STL_LIST:
				fill.height = resize.height = std::max(GetCharacterHeight(FontSize::Normal), GetCharacterHeight(FontSize::Small) + ScaleGUITrad(3));
				size.height = padding.height + 5 * resize.height;

				/* Determine appropriate width for mini station rating graph */
				this->rating_width = 0;
				for (const CargoSpec *cs : _sorted_standard_cargo_specs) {
					this->rating_width = std::max(this->rating_width, GetStringBoundingBox(cs->abbrev, FontSize::Small).width);
				}
				/* Approximately match original 16 pixel wide rating bars by multiplying string width by 1.6 */
				this->rating_width = this->rating_width * 16 / 10;
				break;
		}
	}

	void OnPaint() override
	{
		this->BuildStationsList((Owner)this->window_number);
		this->SortStationsList();

		this->DrawWidgets();
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_STL_SORTBY:
				/* draw arrow pointing up/down for ascending/descending sorting */
				this->DrawSortButton(WID_STL_SORTBY, this->stations.IsDescSortOrder());
				break;

			case WID_STL_LIST: {
				bool rtl = _current_text_dir == TD_RTL;
				Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);
				uint line_height = this->GetWidget<NWidgetBase>(widget)->resize_y;
				/* Spacing between station name and first rating graph. */
				int text_spacing = WidgetDimensions::scaled.hsep_wide;
				/* Spacing between additional rating graphs. */
				int rating_spacing = WidgetDimensions::scaled.hsep_normal;

				auto [first, last] = this->vscroll->GetVisibleRangeIterators(this->stations);
				for (auto it = first; it != last; ++it) {
					const Station *st = *it;
					assert(st->xy != INVALID_TILE);

					/* Do not do the complex check HasStationInUse here, it may be even false
					 * when the order had been removed and the station list hasn't been removed yet */
					assert(st->owner == owner || st->owner == OWNER_NONE);

					int x = DrawString(tr.left, tr.right, tr.top + (line_height - GetCharacterHeight(FontSize::Normal)) / 2, GetString(STR_STATION_LIST_STATION, st->index, st->facilities));
					x += rtl ? -text_spacing : text_spacing;

					/* show cargo waiting and station ratings */
					for (const CargoSpec *cs : _sorted_standard_cargo_specs) {
						CargoType cargo_type = cs->Index();
						if (st->goods[cargo_type].HasRating()) {
							/* For RTL we work in exactly the opposite direction. So
							 * decrement the space needed first, then draw to the left
							 * instead of drawing to the left and then incrementing
							 * the space. */
							if (rtl) {
								x -= rating_width + rating_spacing;
								if (x < tr.left) break;
							}
							StationsWndShowStationRating(x, x + rating_width, tr.top, cargo_type, st->goods[cargo_type].CargoTotalCount(), st->goods[cargo_type].rating);
							if (!rtl) {
								x += rating_width + rating_spacing;
								if (x > tr.right) break;
							}
						}
					}
					tr.top += line_height;
				}

				if (this->vscroll->GetCount() == 0) { // company has no stations
					DrawString(tr.left, tr.right, tr.top + (line_height - GetCharacterHeight(FontSize::Normal)) / 2, STR_STATION_LIST_NONE);
					return;
				}
				break;
			}
		}
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_STL_CAPTION) {
			return GetString(STR_STATION_LIST_CAPTION, this->window_number, this->vscroll->GetCount());
		}

		if (widget == WID_STL_CARGODROPDOWN) {
			if (this->filter.cargoes.None()) return GetString(this->filter.include_no_rating ? STR_STATION_LIST_CARGO_FILTER_ONLY_NO_RATING : STR_STATION_LIST_CARGO_FILTER_NO_CARGO_TYPES);
			if (this->filter.cargoes == _cargo_mask) return GetString(this->filter.include_no_rating ? STR_STATION_LIST_CARGO_FILTER_ALL_AND_NO_RATING : STR_CARGO_TYPE_FILTER_ALL);
			if (HasExactlyOneBit(this->filter.cargoes) && !this->filter.include_no_rating) return GetString(CargoSpec::Get(*this->filter.cargoes.begin())->name);
			return GetString(STR_STATION_LIST_CARGO_FILTER_MULTIPLE);
		}

		return this->Window::GetWidgetString(widget, stringid);
	}

	DropDownList BuildCargoDropDownList(bool expanded) const
	{
		/* Define a custom item consisting of check mark, count string, icon and name string. */
		using DropDownListCargoItem = DropDownCheck<DropDownString<DropDownListIconItem, FontSize::Small, true>>;

		DropDownList list;
		list.push_back(MakeDropDownListStringItem(STR_STATION_LIST_CARGO_FILTER_SELECT_ALL, CargoFilterCriteria::CF_SELECT_ALL));
		list.push_back(MakeDropDownListDividerItem());

		bool any_hidden = false;

		uint16_t count = this->stations_per_cargo_type_no_rating;
		if (count == 0 && !expanded) {
			any_hidden = true;
		} else {
			list.push_back(std::make_unique<DropDownString<DropDownListCheckedItem, FontSize::Small, true>>(fmt::format("{}", count), 0, this->filter.include_no_rating, GetString(STR_STATION_LIST_CARGO_FILTER_NO_RATING), CargoFilterCriteria::CF_NO_RATING, false, count == 0));
		}

		Dimension d = GetLargestCargoIconSize();
		for (const CargoSpec *cs : _sorted_cargo_specs) {
			count = this->stations_per_cargo_type[cs->Index()];
			if (count == 0 && !expanded) {
				any_hidden = true;
			} else {
				list.push_back(std::make_unique<DropDownListCargoItem>(this->filter.cargoes.Test(cs->Index()), fmt::format("{}", count), d, cs->GetCargoIcon(), PAL_NONE, GetString(cs->name), cs->Index(), false, count == 0));
			}
		}

		if (!expanded && any_hidden) {
			if (list.size() > 2) list.push_back(MakeDropDownListDividerItem());
			list.push_back(MakeDropDownListStringItem(STR_STATION_LIST_CARGO_FILTER_EXPAND, CargoFilterCriteria::CF_EXPAND_LIST));
		}

		return list;
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_STL_LIST: {
				auto it = this->vscroll->GetScrolledItemFromWidget(this->stations, pt.y, this, WID_STL_LIST, WidgetDimensions::scaled.framerect.top);
				if (it == this->stations.end()) return; // click out of list bound

				const Station *st = *it;
				/* do not check HasStationInUse - it is slow and may be invalid */
				assert(st->owner == (Owner)this->window_number || st->owner == OWNER_NONE);

				if (_ctrl_pressed) {
					ShowExtraViewportWindow(st->xy);
				} else {
					ScrollMainWindowToTile(st->xy);
				}
				break;
			}

			case WID_STL_TRAIN:
			case WID_STL_TRUCK:
			case WID_STL_BUS:
			case WID_STL_AIRPLANE:
			case WID_STL_SHIP:
				if (_ctrl_pressed) {
					this->filter.facilities.Flip(static_cast<StationFacility>(widget - WID_STL_TRAIN));
					this->ToggleWidgetLoweredState(widget);
				} else {
					for (StationFacility facil : this->filter.facilities.IterateSetBits()) {
						this->RaiseWidget(WID_STL_TRAIN + to_underlying(facil));
					}
					this->filter.facilities = static_cast<StationFacility>(widget - WID_STL_TRAIN);
					this->LowerWidget(widget);
				}
				this->stations.ForceRebuild();
				this->SetDirty();
				SndClickBeep();
				break;

			case WID_STL_FACILALL:
				for (WidgetID i = WID_STL_TRAIN; i <= WID_STL_SHIP; i++) {
					this->LowerWidget(i);
				}

				this->filter.facilities = {StationFacility::Train, StationFacility::TruckStop, StationFacility::BusStop, StationFacility::Airport, StationFacility::Dock};
				this->stations.ForceRebuild();
				this->SetDirty();
				break;

			case WID_STL_SORTBY: // flip sorting method asc/desc
				this->stations.ToggleSortOrder();
				this->SetDirty();
				break;

			case WID_STL_SORTDROPBTN: // select sorting criteria dropdown menu
				ShowDropDownMenu(this, CompanyStationsWindow::sorter_names, this->stations.SortType(), WID_STL_SORTDROPBTN, 0, 0);
				break;

			case WID_STL_CARGODROPDOWN: {
				static std::string cargo_filter;
				this->filter_expanded = false;
				ShowDropDownList(this, this->BuildCargoDropDownList(this->filter_expanded), -1, widget, 0, {DropDownOption::Persist, DropDownOption::Filterable}, &cargo_filter);
				break;
			}
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		if (widget == WID_STL_SORTDROPBTN) {
			if (this->stations.SortType() != index) {
				this->stations.SetSortType(index);

				/* Display the current sort variant */
				this->GetWidget<NWidgetCore>(WID_STL_SORTDROPBTN)->SetString(CompanyStationsWindow::sorter_names[this->stations.SortType()]);

				this->SetDirty();
			}
		}

		if (widget == WID_STL_CARGODROPDOWN) {
			FilterState oldstate = this->filter;

			if (index >= 0 && index < NUM_CARGO) {
				if (_ctrl_pressed) {
					this->filter.cargoes.Flip(static_cast<CargoType>(index));
				} else {
					this->filter.cargoes = static_cast<CargoType>(index);
					this->filter.include_no_rating = false;
				}
			} else if (index == CargoFilterCriteria::CF_NO_RATING) {
				if (_ctrl_pressed) {
					this->filter.include_no_rating = !this->filter.include_no_rating;
				} else {
					this->filter.include_no_rating = true;
					this->filter.cargoes.Reset();
				}
			} else if (index == CargoFilterCriteria::CF_SELECT_ALL) {
				this->filter.cargoes = _cargo_mask;
				this->filter.include_no_rating = true;
			} else if (index == CargoFilterCriteria::CF_EXPAND_LIST) {
				this->filter_expanded = true;
				ReplaceDropDownList(this, this->BuildCargoDropDownList(this->filter_expanded));
				return;
			}

			if (oldstate.cargoes != this->filter.cargoes || oldstate.include_no_rating != this->filter.include_no_rating) {
				this->stations.ForceRebuild();
				this->SetDirty();

				/* Only refresh the list if it's changed. */
				if (_ctrl_pressed) ReplaceDropDownList(this, this->BuildCargoDropDownList(this->filter_expanded));
			}

			/* Always close the list if ctrl is not pressed. */
			if (!_ctrl_pressed) HideDropDownMenu(this);
		}
	}

	void OnGameTick() override
	{
		if (this->stations.NeedResort()) {
			Debug(misc, 3, "Periodic rebuild station list company {}", this->window_number);
			this->SetDirty();
		}
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_STL_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	void OnEditboxChanged(WidgetID wid) override
	{
		if (wid == WID_STL_FILTER) {
			this->string_filter.SetFilterTerm(this->name_editbox.text.GetText());
			this->InvalidateData(TDIWD_FORCE_REBUILD);
		}
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (data == 0) {
			/* This needs to be done in command-scope to enforce rebuilding before resorting invalid data */
			this->stations.ForceRebuild();
		} else {
			this->stations.ForceResort();
		}
	}
};

robin_hood::unordered_flat_map<StationID, uint> CompanyStationsWindow::station_vehicle_calling_counts;

/* Available station sorting functions */
const std::initializer_list<GUIStationList::SortFunction * const> CompanyStationsWindow::sorter_funcs = {
	&StationNameSorter,
	&StationTypeSorter,
	&StationWaitingTotalSorter,
	&StationWaitingAvailableSorter,
	&StationRatingMaxSorter,
	&StationRatingMinSorter,
	&StationVehiclesCallingSorter
};

static constexpr std::initializer_list<NWidgetPart> _nested_company_stations_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_STL_CAPTION),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_STL_TRAIN), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetStringTip(STR_TRAIN, STR_STATION_LIST_USE_CTRL_TO_SELECT_MORE_TOOLTIP), SetFill(0, 1),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_STL_TRUCK), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetStringTip(STR_LORRY, STR_STATION_LIST_USE_CTRL_TO_SELECT_MORE_TOOLTIP), SetFill(0, 1),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_STL_BUS), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetStringTip(STR_BUS, STR_STATION_LIST_USE_CTRL_TO_SELECT_MORE_TOOLTIP), SetFill(0, 1),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_STL_SHIP), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetStringTip(STR_SHIP, STR_STATION_LIST_USE_CTRL_TO_SELECT_MORE_TOOLTIP), SetFill(0, 1),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_STL_AIRPLANE), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetStringTip(STR_PLANE, STR_STATION_LIST_USE_CTRL_TO_SELECT_MORE_TOOLTIP), SetFill(0, 1),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_STL_FACILALL), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetStringTip(STR_ABBREV_ALL, STR_STATION_LIST_SELECT_ALL_FACILITIES_TOOLTIP), SetTextStyle(TextColour::Black, FontSize::Small), SetFill(0, 1),
		NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(5, 0), SetFill(0, 1), EndContainer(),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_STL_CARGODROPDOWN), SetFill(1, 0), SetToolTip(STR_STATION_LIST_USE_CTRL_TO_SELECT_MORE_TOOLTIP),
		NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), SetFill(1, 1), EndContainer(),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_STL_SORTBY), SetMinimalSize(0, 12), SetStringTip(STR_BUTTON_SORT_BY, STR_TOOLTIP_SORT_ORDER),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_STL_SORTDROPBTN), SetMinimalSize(0, 12), SetStringTip(STR_SORT_BY_NAME, STR_TOOLTIP_SORT_CRITERIA), // widget_data gets overwritten.
		NWidget(WWT_EDITBOX, Colours::Grey, WID_STL_FILTER), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_LIST_FILTER_OSKTITLE, STR_LIST_FILTER_TOOLTIP),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_STL_LIST), SetMinimalSize(346, 125), SetResize(1, 10), SetToolTip(STR_STATION_LIST_TOOLTIP), SetScrollbar(WID_STL_SCROLLBAR), EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_STL_SCROLLBAR),
			NWidget(WWT_RESIZEBOX, Colours::Grey),
		EndContainer(),
	EndContainer(),
};

static WindowDesc _company_stations_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "list_stations", 358, 162,
	WindowClass::StationList, WindowClass::None,
	{},
	_nested_company_stations_widgets
);

/**
 * Opens window with list of company's stations
 *
 * @param company whose stations' list show
 */
void ShowCompanyStations(CompanyID company)
{
	if (!Company::IsValidID(company)) return;

	AllocateWindowDescFront<CompanyStationsWindow>(_company_stations_desc, company);
}

static constexpr std::initializer_list<NWidgetPart> _nested_station_view_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_IMGBTN, Colours::Grey, WID_SV_RENAME), SetAspect(WidgetDimensions::ASPECT_RENAME), SetSpriteTip(SPR_RENAME, STR_NULL),
		NWidget(WWT_CAPTION, Colours::Grey, WID_SV_CAPTION),
		NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_SV_LOCATION), SetAspect(WidgetDimensions::ASPECT_LOCATION), SetSpriteTip(SPR_GOTO_LOCATION, STR_STATION_VIEW_CENTER_TOOLTIP),
		NWidget(WWT_DEBUGBOX, Colours::Grey),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_SV_GROUP), SetMinimalSize(81, 12), SetFill(1, 1), SetStringTip(STR_STATION_VIEW_GROUP),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_SV_GROUP_BY), SetMinimalSize(168, 12), SetResize(1, 0), SetFill(0, 1), SetToolTip(STR_TOOLTIP_GROUP_ORDER),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_SORT_ORDER), SetMinimalSize(81, 12), SetFill(1, 1), SetStringTip(STR_BUTTON_SORT_BY, STR_TOOLTIP_SORT_ORDER),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_SV_SORT_BY), SetMinimalSize(168, 12), SetResize(1, 0), SetFill(0, 1), SetToolTip(STR_TOOLTIP_SORT_CRITERIA),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_SV_WAITING), SetMinimalSize(237, 44), SetResize(1, 10), SetScrollbar(WID_SV_SCROLLBAR), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_SV_SCROLLBAR),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_SV_ACCEPT_RATING_LIST), SetMinimalSize(249, 23), SetResize(1, 0), EndContainer(),
	NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_ACCEPTS_RATINGS), SetMinimalSize(46, 12), SetResize(1, 0), SetFill(1, 1),
				SetStringTip(STR_STATION_VIEW_RATINGS_BUTTON, STR_STATION_VIEW_RATINGS_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_HISTORY), SetMinimalSize(60, 12), SetResize(1, 0), SetFill(1, 1),
				SetStringTip(STR_STATION_VIEW_HISTORY_BUTTON, STR_STATION_VIEW_HISTORY_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_DEPARTURES), SetMinimalSize(46, 12), SetResize(1, 0), SetFill(1, 1),
				SetStringTip(STR_STATION_VIEW_DEPARTURES_BUTTON, STR_STATION_VIEW_DEPARTURES_TOOLTIP),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_SV_CLOSE_AIRPORT_SEL),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_SV_CLOSE_AIRPORT), SetMinimalSize(45, 12), SetResize(1, 0), SetFill(1, 1),
					SetStringTip(STR_STATION_VIEW_CLOSE_AIRPORT, STR_STATION_VIEW_CLOSE_AIRPORT_TOOLTIP),
		EndContainer(),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_SV_CATCHMENT), SetMinimalSize(45, 12), SetResize(1, 0), SetFill(1, 1), SetStringTip(STR_BUTTON_CATCHMENT, STR_TOOLTIP_CATCHMENT),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_TRAINS), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetFill(0, 1), SetStringTip(STR_TRAIN, STR_STATION_VIEW_SCHEDULED_TRAINS_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_ROADVEHS), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetFill(0, 1), SetStringTip(STR_LORRY, STR_STATION_VIEW_SCHEDULED_ROAD_VEHICLES_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_SHIPS), SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetFill(0, 1), SetStringTip(STR_SHIP, STR_STATION_VIEW_SCHEDULED_SHIPS_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_PLANES),  SetAspect(WidgetDimensions::ASPECT_VEHICLE_ICON), SetFill(0, 1), SetStringTip(STR_PLANE, STR_STATION_VIEW_SCHEDULED_AIRCRAFT_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SV_R3R_YARDS), SetMinimalSize(45, 12), SetResize(1, 0), SetFill(1, 1), SetStringTip(STR_R3R_YARD_BUTTON, STR_R3R_YARD_BUTTON_TOOLTIP),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

void ShowStationYardWindow(StationID station);

enum SortOrder : uint8_t {
	SO_DESCENDING,
	SO_ASCENDING
};

class CargoDataEntry;

/** Ways of sorting cargo in the UI. */
enum class CargoSortType : uint8_t {
	AsGrouping,    ///< by the same principle the entries are being grouped
	Count,         ///< by amount of cargo
	StationString, ///< by station name
	StationID,     ///< by station id
	CargoType,     ///< by cargo type
};

class CargoSorter {
public:
	using is_transparent = void;
	CargoSorter(CargoSortType t = CargoSortType::StationID, SortOrder o = SO_ASCENDING) : type(t), order(o) {}
	CargoSortType GetSortType() {return this->type;}
	bool operator()(const CargoDataEntry &cd1, const CargoDataEntry &cd2) const;
	bool operator()(const CargoDataEntry &cd1, const std::unique_ptr<CargoDataEntry> &cd2) const { return this->operator()(cd1, *cd2); }
	bool operator()(const std::unique_ptr<CargoDataEntry> &cd1, const CargoDataEntry &cd2) const { return this->operator()(*cd1, cd2); }
	bool operator()(const std::unique_ptr<CargoDataEntry> &cd1, const std::unique_ptr<CargoDataEntry> &cd2) const { return this->operator()(*cd1, *cd2); }

private:
	CargoSortType type;
	SortOrder order;

	template <class Tid>
	bool SortId(Tid st1, Tid st2) const;
	bool SortCount(const CargoDataEntry &cd1, const CargoDataEntry &cd2) const;
	bool SortStation(StationID st1, StationID st2) const;
};

typedef std::set<std::unique_ptr<CargoDataEntry>, CargoSorter> CargoDataSet;

/**
 * A cargo data entry representing one possible row in the station view window's
 * top part. Cargo data entries form a tree where each entry can have several
 * children. Parents keep track of the sums of their children's cargo counts.
 */
class CargoDataEntry {
public:
	CargoDataEntry();
	~CargoDataEntry();

	/**
	 * Insert a new child or retrieve an existing child using a station ID as ID.
	 * @param station ID of the station for which an entry shall be created or retrieved
	 * @return a child entry associated with the given station.
	 */
	CargoDataEntry &InsertOrRetrieve(StationID station)
	{
		return this->InsertOrRetrieve<StationID>(station);
	}

	/**
	 * Insert a new child or retrieve an existing child using a cargo type as ID.
	 * @param cargo type of the cargo for which an entry shall be created or retrieved
	 * @return a child entry associated with the given cargo.
	 */
	CargoDataEntry &InsertOrRetrieve(CargoType cargo)
	{
		return this->InsertOrRetrieve<CargoType>(cargo);
	}

	void Update(uint count);

	/**
	 * Remove a child associated with the given station.
	 * @param station ID of the station for which the child should be removed.
	 */
	void Remove(StationID station)
	{
		CargoDataEntry t(station);
		this->Remove(t);
	}

	/**
	 * Remove a child associated with the given cargo.
	 * @param cargo type of the cargo for which the child should be removed.
	 */
	void Remove(CargoType cargo)
	{
		CargoDataEntry t(cargo);
		this->Remove(t);
	}

	/**
	 * Retrieve a child for the given station. Return nullptr if it doesn't exist.
	 * @param station ID of the station the child we're looking for is associated with.
	 * @return a child entry for the given station or nullptr.
	 */
	CargoDataEntry *Retrieve(StationID station) const
	{
		CargoDataEntry t(station);
		return this->Retrieve(this->children->find(t));
	}

	/**
	 * Retrieve a child for the given cargo. Return nullptr if it doesn't exist.
	 * @param cargo type of the cargo the child we're looking for is associated with.
	 * @return a child entry for the given cargo or nullptr.
	 */
	CargoDataEntry *Retrieve(CargoType cargo) const
	{
		CargoDataEntry t(cargo);
		return this->Retrieve(this->children->find(t));
	}

	void Resort(CargoSortType type, SortOrder order);

	/**
	 * Get the station ID for this entry.
	 * @return The station this cargo is at.
	 */
	StationID GetStation() const { return this->station; }

	/**
	 * Get the cargo type for this entry.
	 * @return The type of cargo.
	 */
	CargoType GetCargo() const { return this->cargo; }

	/**
	 * Get the cargo count for this entry.
	 * @return The amount of cargo.
	 */
	uint GetCount() const { return this->count; }

	/**
	 * Get the parent entry for this entry.
	 * @return The parent entry, can be \c nullptr.
	 */
	CargoDataEntry *GetParent() const { return this->parent; }

	/**
	 * Get the number of children for this entry.
	 * @return The number of children.
	 */
	uint GetNumChildren() const { return this->num_children; }

	/**
	 * Get an iterator pointing to the begin of the set of children.
	 * @return Iterator at the begin of our children.
	 */
	CargoDataSet::iterator Begin() const { return this->children->begin(); }

	/**
	 * Get an iterator pointing to the end of the set of children.
	 * @return Iterator at the end of our children.
	 */
	CargoDataSet::iterator End() const { return this->children->end(); }

	/**
	 * Has this entry transfers.
	 * @return \c true iff the transfers state has been set.
	 */
	bool HasTransfers() const { return this->transfers; }

	/**
	 * Set the transfers state.
	 * @param value The new transfers state.
	 */
	void SetTransfers(bool value) { this->transfers = value; }

	void Clear();

	CargoDataEntry(StationID station, uint count, CargoDataEntry *parent);
	CargoDataEntry(CargoType cargo, uint count, CargoDataEntry *parent);
	CargoDataEntry(StationID station);
	CargoDataEntry(CargoType cargo);

private:
	CargoDataEntry *Retrieve(CargoDataSet::iterator i) const;

	template <class Tid>
	CargoDataEntry &InsertOrRetrieve(Tid s);

	void Remove(CargoDataEntry &entry);
	void IncrementSize();

	CargoDataEntry *parent;   ///< the parent of this entry.
	const union {
		StationID station;    ///< ID of the station this entry is associated with.
		struct {
			CargoType cargo;  ///< ID of the cargo this entry is associated with.
			bool transfers;   ///< If there are transfers for this cargo.
		};
	};
	uint num_children;        ///< the number of subentries belonging to this entry.
	uint count;               ///< sum of counts of all children or amount of cargo for this entry.
	std::unique_ptr<CargoDataSet> children;   ///< the children of this entry.
};

CargoDataEntry::CargoDataEntry() :
	parent(nullptr),
	station(StationID::Invalid()),
	num_children(0),
	count(0),
	children(std::make_unique<CargoDataSet>(CargoSorter(CargoSortType::CargoType)))
{}

CargoDataEntry::CargoDataEntry(CargoType cargo, uint count, CargoDataEntry *parent) :
	parent(parent),
	cargo(cargo),
	num_children(0),
	count(count),
	children(std::make_unique<CargoDataSet>())
{}

CargoDataEntry::CargoDataEntry(StationID station, uint count, CargoDataEntry *parent) :
	parent(parent),
	station(station),
	num_children(0),
	count(count),
	children(std::make_unique<CargoDataSet>())
{}

CargoDataEntry::CargoDataEntry(StationID station) :
	parent(nullptr),
	station(station),
	num_children(0),
	count(0),
	children(nullptr)
{}

CargoDataEntry::CargoDataEntry(CargoType cargo) :
	parent(nullptr),
	cargo(cargo),
	num_children(0),
	count(0),
	children(nullptr)
{}

CargoDataEntry::~CargoDataEntry()
{
	this->Clear();
}

/**
 * Delete all subentries, reset count and num_children and adapt parent's count.
 */
void CargoDataEntry::Clear()
{
	if (this->children != nullptr) this->children->clear();
	if (this->parent != nullptr) this->parent->count -= this->count;
	this->count = 0;
	this->num_children = 0;
}

/**
 * Remove a subentry from this one and delete it.
 * @param entry The entry to be removed. This may also be a synthetic entry
 * which only contains the ID of the entry to be removed. In this case child is
 * not deleted.
 */
void CargoDataEntry::Remove(CargoDataEntry &entry)
{
	CargoDataSet::iterator i = this->children->find(entry);
	if (i != this->children->end()) this->children->erase(i);
}

/**
 * Retrieve a subentry or insert it if it doesn't exist, yet.
 * @tparam ID type of ID: either StationID or CargoType
 * @param child_id ID of the child to be inserted or retrieved.
 * @return the new or retrieved subentry
 */
template <class Tid>
CargoDataEntry &CargoDataEntry::InsertOrRetrieve(Tid child_id)
{
	CargoDataEntry tmp(child_id);
	CargoDataSet::iterator i = this->children->find(tmp);
	if (i == this->children->end()) {
		IncrementSize();
		return **(this->children->insert(std::make_unique<CargoDataEntry>(child_id, 0, this)).first);
	} else {
		assert(this->children->value_comp().GetSortType() != CargoSortType::Count);
		return **i;
	}
}

/**
 * Update the count for this entry and propagate the change to the parent entry
 * if there is one.
 * @param count the amount to be added to this entry
 */
void CargoDataEntry::Update(uint count)
{
	this->count += count;
	if (this->parent != nullptr) this->parent->Update(count);
}

/**
 * Increment
 */
void CargoDataEntry::IncrementSize()
{
	 ++this->num_children;
	 if (this->parent != nullptr) this->parent->IncrementSize();
}

void CargoDataEntry::Resort(CargoSortType type, SortOrder order)
{
	auto new_children = std::make_unique<CargoDataSet>(CargoSorter(type, order));
	new_children->merge(*this->children);
	this->children = std::move(new_children);
}

CargoDataEntry *CargoDataEntry::Retrieve(CargoDataSet::iterator i) const
{
	if (i == this->children->end()) {
		return nullptr;
	} else {
		assert(this->children->value_comp().GetSortType() != CargoSortType::Count);
		return i->get();
	}
}

bool CargoSorter::operator()(const CargoDataEntry &cd1, const CargoDataEntry &cd2) const
{
	switch (this->type) {
		case CargoSortType::StationID:
			return this->SortId<StationID>(cd1.GetStation(), cd2.GetStation());
		case CargoSortType::CargoType:
			return this->SortId<CargoType>(cd1.GetCargo(), cd2.GetCargo());
		case CargoSortType::Count:
			return this->SortCount(cd1, cd2);
		case CargoSortType::StationString:
			return this->SortStation(cd1.GetStation(), cd2.GetStation());
		default:
			NOT_REACHED();
	}
}

template <class Tid>
bool CargoSorter::SortId(Tid st1, Tid st2) const
{
	return (this->order == SO_ASCENDING) ? st1 < st2 : st2 < st1;
}

bool CargoSorter::SortCount(const CargoDataEntry &cd1, const CargoDataEntry &cd2) const
{
	uint c1 = cd1.GetCount();
	uint c2 = cd2.GetCount();
	if (c1 == c2) {
		return this->SortStation(cd1.GetStation(), cd2.GetStation());
	} else if (this->order == SO_ASCENDING) {
		return c1 < c2;
	} else {
		return c2 < c1;
	}
}

bool CargoSorter::SortStation(StationID st1, StationID st2) const
{
	if (!Station::IsValidID(st1)) {
		return Station::IsValidID(st2) ? this->order == SO_ASCENDING : this->SortId(st1, st2);
	} else if (!Station::IsValidID(st2)) {
		return order == SO_DESCENDING;
	}

	int res = StrNaturalCompare(Station::Get(st1)->GetCachedName(), Station::Get(st2)->GetCachedName()); // Sort by name (natural sorting).
	if (res == 0) {
		return this->SortId(st1, st2);
	} else {
		return (this->order == SO_ASCENDING) ? res < 0 : res > 0;
	}
}

/**
 * The StationView window
 */
struct StationViewWindow : public Window {
	/**
	 * A row being displayed in the cargo view (as opposed to being "hidden" behind a plus sign).
	 */
	struct RowDisplay {
		RowDisplay(CargoDataEntry *f, StationID n) : filter(f), next_station(n) {}
		RowDisplay(CargoDataEntry *f, CargoType n) : filter(f), next_cargo(n) {}

		/**
		 * Parent of the cargo entry belonging to the row.
		 */
		CargoDataEntry *filter;
		union {
			/**
			 * ID of the station belonging to the entry actually displayed if it's to/from/via.
			 */
			StationID next_station;

			/**
			 * ID of the cargo belonging to the entry actually displayed if it's cargo.
			 */
			CargoType next_cargo;
		};
	};

	typedef std::vector<RowDisplay> CargoDataVector;

	static const int NUM_COLUMNS = 4; ///< Number of "columns" in the cargo view: cargo, from, via, to

	/**
	 * Type of data invalidation.
	 */
	enum Invalidation : uint16_t {
		INV_FLOWS = 0x100, ///< The planned flows have been recalculated and everything has to be updated.
		INV_CARGO = 0x200  ///< Some cargo has been added or removed.
	};

	/**
	 * Type of grouping used in each of the "columns".
	 */
	enum Grouping : uint8_t {
		GR_SOURCE,      ///< Group by source of cargo ("from").
		GR_NEXT,        ///< Group by next station ("via").
		GR_DESTINATION, ///< Group by estimated final destination ("to").
		GR_CARGO,       ///< Group by cargo type.
	};

	/**
	 * Display mode of the cargo view.
	 */
	enum Mode : uint8_t {
		MODE_WAITING, ///< Show cargo waiting at the station.
		MODE_PLANNED  ///< Show cargo planned to pass through the station.
	};

	uint expand_shrink_width = 0; ///< The width allocated to the expand/shrink 'button'
	int rating_lines = RATING_LINES; ///< Number of lines in the cargo ratings view.
	int accepts_lines = ACCEPTS_LINES; ///< Number of lines in the accepted cargo view.
	int line_height = 0; ///< Height of a cargo line.
	Dimension cargo_icon_size{}; ///< Size of largest cargo icon.
	Scrollbar *vscroll = nullptr;

	/* Height of the #WID_SV_ACCEPT_RATING_LIST widget for different views. */
	static constexpr uint RATING_LINES = 13; ///< Height in lines of the cargo ratings view.
	static constexpr uint ACCEPTS_LINES = 3; ///< Height in lines of the accepted cargo view.

	/** Names of the sorting options in the dropdown. */
	static inline const StringID sort_names[] = {
		STR_STATION_VIEW_WAITING_STATION,
		STR_STATION_VIEW_WAITING_AMOUNT,
		STR_STATION_VIEW_PLANNED_STATION,
		STR_STATION_VIEW_PLANNED_AMOUNT,
	};
	/** Names of the grouping options in the dropdown. */
	static inline const StringID group_names[] = {
		STR_STATION_VIEW_GROUP_S_V_D,
		STR_STATION_VIEW_GROUP_S_D_V,
		STR_STATION_VIEW_GROUP_V_S_D,
		STR_STATION_VIEW_GROUP_V_D_S,
		STR_STATION_VIEW_GROUP_D_S_V,
		STR_STATION_VIEW_GROUP_D_V_S,
	};

	/**
	 * Sort types of the different 'columns'.
	 * In fact only CargoSortType::Count and CargoSortType::AsGrouping are active and you can only
	 * sort all the columns in the same way. The other options haven't been
	 * included in the GUI due to lack of space.
	 */
	std::array<CargoSortType, NUM_COLUMNS> sortings{};

	/** Sort order (ascending/descending) for the 'columns'. */
	std::array<SortOrder, NUM_COLUMNS> sort_orders{};

	int scroll_to_row = INT_MAX;                 ///< If set, scroll the main viewport to the station pointed to by this row.
	int grouping_index = 0;                      ///< Currently selected entry in the grouping drop down.
	int ratings_list_y = 0;                      ///< Y coordinate of first line in station ratings panel.
	Mode current_mode{};                         ///< Currently selected display mode of cargo view.
	std::array<Grouping, NUM_COLUMNS> groupings; ///< Grouping modes for the different columns.

	CargoDataEntry expanded_rows{}; ///< Parent entry of currently expanded rows.
	CargoDataEntry cached_destinations{}; ///< Cache for the flows passing through this station.
	/**
	 * R3R (第 617 轮): destination-keyed display cache built from GoodsEntryData::dest_flows,
	 * shaped [cargo][via] -> {dest: amount}. It is the destination-keyed counterpart of
	 * cached_destinations: the table is produced by the link graph job (Path::AddFlow on the
	 * worker thread), so the GUI only has to copy the station's own table once instead of
	 * running the native EstimateDestinations() recursion over origin-keyed flows.
	 */
	CargoDataEntry cached_dest_by_via{};
	CargoDataVector displayed_rows{}; ///< Parent entry of currently displayed rows (including collapsed ones).

	bool place_object_active = false;

	StationViewWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		const Station *st = Station::Get(window_number);
		this->CreateNestedTree();
		this->GetWidget<NWidgetStacked>(WID_SV_CLOSE_AIRPORT_SEL)->SetDisplayedPlane(st->facilities.Test(StationFacility::Airport) ? 0 : SZSP_NONE);
		this->vscroll = this->GetScrollbar(WID_SV_SCROLLBAR);
		/* Nested widget tree creation is done in two steps to ensure that this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS) exists in UpdateWidgetSize(). */
		this->FinishInitNested(window_number);

		this->groupings[0] = GR_CARGO;
		this->sortings[0] = CargoSortType::AsGrouping;
		this->SelectGroupBy(_settings_client.gui.station_gui_group_order);
		this->SelectSortBy(_settings_client.gui.station_gui_sort_by);
		this->sort_orders[0] = SO_ASCENDING;
		this->SelectSortOrder((SortOrder)_settings_client.gui.station_gui_sort_order);
		this->owner = st->owner;
		ZoningStationWindowOpenClose(st);
	}

	void OnInit() override
	{
		this->cargo_icon_size = GetLargestCargoIconSize();
		this->line_height = std::max<int>(GetCharacterHeight(FontSize::Normal), this->cargo_icon_size.height);
		this->expand_shrink_width = std::max(GetCharacterWidth(FontSize::Normal, '-'), GetCharacterWidth(FontSize::Normal, '+'));

		const Station *st = Station::Get(this->window_number);
		SetWidgetDisabledState(WID_SV_HISTORY, st->station_cargo_history_cargoes.None());
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		ZoningStationWindowOpenClose(Station::Get(window_number));
		CloseWindowById(WindowClass::TrainList,       VehicleListIdentifier(VehicleListType::Station, VehicleType::Train,    this->owner, this->window_number).ToWindowNumber(), false);
		CloseWindowById(WindowClass::RoadVehicleList, VehicleListIdentifier(VehicleListType::Station, VehicleType::Road,     this->owner, this->window_number).ToWindowNumber(), false);
		CloseWindowById(WindowClass::ShipList,        VehicleListIdentifier(VehicleListType::Station, VehicleType::Ship,     this->owner, this->window_number).ToWindowNumber(), false);
		CloseWindowById(WindowClass::AircraftList,    VehicleListIdentifier(VehicleListType::Station, VehicleType::Aircraft, this->owner, this->window_number).ToWindowNumber(), false);

		SetViewportCatchmentStation(Station::Get(this->window_number), false);
		this->Window::Close();
	}

	/**
	 * Show a certain cargo entry characterized by source/next/dest station, cargo type and amount of cargo at the
	 * right place in the cargo view. I.e. update as many rows as are expanded following that characterization.
	 * @param data Root entry of the tree.
	 * @param cargo Cargo type of the entry to be shown.
	 * @param source Source station of the entry to be shown.
	 * @param next Next station the cargo to be shown will visit.
	 * @param dest Final destination of the cargo to be shown.
	 * @param count Amount of cargo to be shown.
	 */
	void ShowCargo(CargoDataEntry *data, CargoType cargo, StationID source, StationID next, StationID dest, uint count)
	{
		if (count == 0) return;
		bool auto_distributed = _settings_game.linkgraph.GetDistributionType(cargo) != DistributionType::Manual;
		const CargoDataEntry *expand = &this->expanded_rows;
		for (int i = 0; i < NUM_COLUMNS && expand != nullptr; ++i) {
			switch (groupings[i]) {
				case GR_CARGO:
					assert(i == 0);
					data = &data->InsertOrRetrieve(cargo);
					data->SetTransfers(source != this->window_number);
					expand = expand->Retrieve(cargo);
					break;
				case GR_SOURCE:
					if (auto_distributed || source != this->window_number) {
						data = &data->InsertOrRetrieve(source);
						expand = expand->Retrieve(source);
					}
					break;
				case GR_NEXT:
					if (auto_distributed) {
						data = &data->InsertOrRetrieve(next);
						expand = expand->Retrieve(next);
					}
					break;
				case GR_DESTINATION:
					if (auto_distributed) {
						data = &data->InsertOrRetrieve(dest);
						expand = expand->Retrieve(dest);
					}
					break;
			}
		}
		data->Update(count);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_SV_WAITING:
				fill.height = resize.height = this->line_height;
				size.height = 4 * resize.height + padding.height;
				break;

			case WID_SV_ACCEPT_RATING_LIST:
				size.height = ((this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS)->GetString() == STR_STATION_VIEW_RATINGS_BUTTON) ? this->accepts_lines : this->rating_lines) * GetCharacterHeight(FontSize::Normal) + padding.height;
				break;

			case WID_SV_GROUP_BY:
			case WID_SV_SORT_BY: {
				uint width = 0;
				for (StringID str : StationViewWindow::group_names) {
					width = std::max(width, GetStringBoundingBox(str).width);
				}
				for (StringID str : StationViewWindow::sort_names) {
					width = std::max(width, GetStringBoundingBox(str).width);
				}
				size.width = width + padding.width;
				break;
			}
		}
	}

	bool OnTooltip(Point pt, WidgetID widget, TooltipCloseCondition close_cond) override
	{
		if (widget == WID_SV_RENAME) {
			GuiShowTooltips(this, GetEncodedString(STR_STATION_VIEW_RENAME_TOOLTIP_EXTRA, STR_STATION_VIEW_EDIT_TOOLTIP, STR_BUTTON_DEFAULT), close_cond);
			return true;
		}

		if (widget != WID_SV_ACCEPT_RATING_LIST || this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS)->GetString() == STR_STATION_VIEW_RATINGS_BUTTON ||
				_settings_client.gui.station_rating_tooltip_mode == SRTM_OFF) {
			return false;
		}

		int ofs_y = pt.y - this->ratings_list_y;
		if (ofs_y < 0) return false;

		const Station *st = Station::Get(this->window_number);
		for (const CargoSpec *cs : _sorted_standard_cargo_specs) {
			const GoodsEntry *ge = &st->goods[cs->Index()];
			if (!ge->HasRating() && ge->IsSupplyAllowed()) continue;
			ofs_y -= GetCharacterHeight(FontSize::Normal);
			if (ofs_y < 0) {
				if (ge->HasRating()) GuiShowStationRatingTooltip(this, st, cs);
				break;
			}
		}

		return true;
	}

	void OnPaint() override
	{
		const Station *st = Station::Get(this->window_number);
		CargoDataEntry cargo;
		BuildCargoList(&cargo, st);

		this->vscroll->SetCount(cargo.GetNumChildren()); // update scrollbar

		EnumBitSet<VehicleType, uint8_t> have_veh_types{};
		IterateOrderRefcountMapForDestinationID(st->index, [&](CompanyID cid, OrderType order_type, VehicleType veh_type, uint32_t refcount) {
			have_veh_types.Set(veh_type);
			return true;
		});

		/* disable some buttons */
		this->SetWidgetDisabledState(WID_SV_RENAME,   st->owner != _local_company);
		this->SetWidgetDisabledState(WID_SV_TRAINS,   !st->facilities.Test(StationFacility::Train) && !have_veh_types.Test(VehicleType::Train));
		this->SetWidgetDisabledState(WID_SV_ROADVEHS, !st->facilities.Test(StationFacility::TruckStop) && !st->facilities.Test(StationFacility::BusStop) && !have_veh_types.Test(VehicleType::Road));
		this->SetWidgetDisabledState(WID_SV_SHIPS,    !st->facilities.Test(StationFacility::Dock) && !have_veh_types.Test(VehicleType::Ship));
		this->SetWidgetDisabledState(WID_SV_PLANES,   !st->facilities.Test(StationFacility::Airport) && !have_veh_types.Test(VehicleType::Aircraft));
		this->SetWidgetDisabledState(WID_SV_CLOSE_AIRPORT, !st->facilities.Test(StationFacility::Airport) || st->owner != _local_company || st->owner == OWNER_NONE); // Also consider SE, where _local_company == OWNER_NONE
		this->SetWidgetLoweredState(WID_SV_CLOSE_AIRPORT, st->facilities.Test(StationFacility::Airport) && st->airport.blocks.Test(AirportBlock::AirportClosed));

		extern const Station *_viewport_highlight_station;
		this->SetWidgetDisabledState(WID_SV_CATCHMENT, st->facilities.None());
		this->SetWidgetLoweredState(WID_SV_CATCHMENT, _viewport_highlight_station == st);

		this->DrawWidgets();

		if (!this->IsShaded()) {
			/* Draw 'accepted cargo' or 'cargo ratings'. */
			const NWidgetBase *wid = this->GetWidget<NWidgetBase>(WID_SV_ACCEPT_RATING_LIST);
			const Rect r = wid->GetCurrentRect();
			if (this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS)->GetString() == STR_STATION_VIEW_RATINGS_BUTTON) {
				int lines = this->DrawAcceptedCargo(r);
				if (lines > this->accepts_lines) { // Resize the widget, and perform re-initialization of the window.
					this->accepts_lines = lines;
					this->ReInit();
					return;
				}
			} else {
				int lines = this->DrawCargoRatings(r);
				if (lines > this->rating_lines) { // Resize the widget, and perform re-initialization of the window.
					this->rating_lines = lines;
					this->ReInit();
					return;
				}
			}

			/* Draw arrow pointing up/down for ascending/descending sorting */
			this->DrawSortButton(WID_SV_SORT_ORDER, sort_orders[1] != SO_ASCENDING);

			int pos = this->vscroll->GetPosition();

			int maxrows = this->vscroll->GetCapacity();

			displayed_rows.clear();

			/* Draw waiting cargo. */
			NWidgetBase *nwi = this->GetWidget<NWidgetBase>(WID_SV_WAITING);
			Rect waiting_rect = nwi->GetCurrentRect().Shrink(WidgetDimensions::scaled.framerect);
			this->DrawEntries(cargo, waiting_rect, pos, maxrows, 0);
			scroll_to_row = INT_MAX;
		}
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_SV_CAPTION) {
			const Station *st = Station::Get(this->window_number);
			return GetString(STR_STATION_VIEW_CAPTION, st->index, st->facilities);
		}

		return this->Window::GetWidgetString(widget, stringid);
	}

	/**
	 * R3R (第 617 轮): build the destination-keyed display cache from
	 * GoodsEntryData::dest_flows (how many end where, and via which next hop).
	 *
	 * The table is computed in the link graph job thread (LinkGraphJob::Path::AddFlow
	 * accumulates Node::Dests(), FinaliseJob swaps it into GoodsEntryData::dest_flows),
	 * so this only copies this station's table into the display shape
	 * [cargo][via] -> {dest: amount}. No recursion across stations, no proportional
	 * estimation from origin-keyed flows.
	 *
	 * @param cargo Cargo to build the cache for.
	 * @return The cached entry for \a cargo, or nullptr when the station has no valid
	 *         destination-keyed table for that cargo.
	 */
	const CargoDataEntry *GetDestByVia(CargoType cargo)
	{
		if (this->cached_dest_by_via.Retrieve(cargo) != nullptr) return this->cached_dest_by_via.Retrieve(cargo);

		CargoDataEntry &entry = this->cached_dest_by_via.InsertOrRetrieve(cargo);
		entry.Clear();

		const GoodsEntry &ge = Station::Get(this->window_number)->goods[cargo];
		if (ge.data == nullptr || !ge.data->dest_flows_valid) return nullptr;

		for (const FlowStat &fs : ge.data->dest_flows) {
			if (fs.IsInvalid()) continue;
			const StationID dest = fs.GetOrigin();
			uint32_t prev_count = 0;
			for (FlowStat::const_iterator it = fs.begin(); it != fs.end(); ++it) {
				const uint32_t share = it->first - prev_count;
				prev_count = it->first;
				if (share == 0) continue;
				entry.InsertOrRetrieve(it->second).InsertOrRetrieve(dest).Update(share);
			}
		}
		return &entry;
	}

	/**
	 * Rebuild the cache for estimated destinations which is used to quickly show the "destination" entries
	 * even if we actually don't know the destination of a certain packet from just looking at it.
	 * @param cargo Cargo to recalculate the cache for.
	 */
	void RecalcDestinations(CargoType cargo)
	{
		const Station *st = Station::Get(this->window_number);
		CargoDataEntry &entry = cached_destinations.InsertOrRetrieve(cargo);
		entry.Clear();

		if (st->goods[cargo].data == nullptr) return;

		const FlowStatMap &flows = st->goods[cargo].data->flows;
		for (const auto &it : flows) {
			StationID from = it.GetOrigin();
			CargoDataEntry &source_entry = entry.InsertOrRetrieve(from);
			uint32_t prev_count = 0;
			for (const auto &flow_it : it) {
				StationID via = flow_it.second;
				CargoDataEntry &via_entry = source_entry.InsertOrRetrieve(via);
				if (via == this->window_number) {
					via_entry.InsertOrRetrieve(via).Update(flow_it.first - prev_count);
				} else {
					EstimateDestinations(cargo, from, via, flow_it.first - prev_count, via_entry);
				}
				prev_count = flow_it.first;
			}
		}
	}

	/**
	 * Estimate the amounts of cargo per final destination for a given cargo, source station and next hop and
	 * save the result as children of the given CargoDataEntry.
	 * @param cargo type of the cargo to estimate destinations for.
	 * @param source Source station of the given batch of cargo.
	 * @param next Intermediate hop to start the calculation at ("next hop").
	 * @param count Size of the batch of cargo.
	 * @param dest CargoDataEntry to save the results in.
	 */
	void EstimateDestinations(CargoType cargo, StationID source, StationID next, uint count, CargoDataEntry &dest, uint depth = 0)
	{
		if (depth <= 128 && Station::IsValidID(next) && Station::IsValidID(source)) {
			CargoDataEntry tmp;
			const GoodsEntry &ge = Station::Get(next)->goods[cargo];

			if (ge.data != nullptr) {
				const FlowStatMap &flowmap = ge.data->flows;
				FlowStatMap::const_iterator map_it = flowmap.find(source);
				if (map_it != flowmap.end()) {
					uint32_t prev_count = 0;
					for (FlowStat::const_iterator i = map_it->begin(); i != map_it->end(); ++i) {
						tmp.InsertOrRetrieve(i->second).Update(i->first - prev_count);
						prev_count = i->first;
					}
				}
			}

			if (tmp.GetCount() == 0) {
				dest.InsertOrRetrieve(StationID::Invalid()).Update(count);
			} else {
				uint sum_estimated = 0;
				while (sum_estimated < count) {
					for (CargoDataSet::iterator i = tmp.Begin(); i != tmp.End() && sum_estimated < count; ++i) {
						CargoDataEntry &child = **i;
						uint estimate = DivideApprox(child.GetCount() * count, tmp.GetCount());
						if (estimate == 0) estimate = 1;

						sum_estimated += estimate;
						if (sum_estimated > count) {
							estimate -= sum_estimated - count;
							sum_estimated = count;
						}

						if (estimate > 0) {
							if (child.GetStation() == next) {
								dest.InsertOrRetrieve(next).Update(estimate);
							} else {
								EstimateDestinations(cargo, source, child.GetStation(), estimate, dest, depth + 1);
							}
						}
					}

				}
			}
		} else {
			dest.InsertOrRetrieve(StationID::Invalid()).Update(count);
		}
	}

	/**
	 * Build up the cargo view for PLANNED mode and a specific cargo.
	 * @param cargo Cargo to show.
	 * @param flows The current station's flows for that cargo.
	 * @param entry The CargoDataEntry to save the results in.
	 */
	void BuildFlowList(CargoType cargo, const FlowStatMap &flows, CargoDataEntry *entry)
	{
		const CargoDataEntry *dest_by_via = this->GetDestByVia(cargo);
		auto get_source_dest = [&]() -> const CargoDataEntry * {
			if (this->cached_destinations.Retrieve(cargo) == nullptr) {
				this->RecalcDestinations(cargo);
			}
			return this->cached_destinations.Retrieve(cargo);
		};
		for (FlowStatMap::const_iterator it = flows.begin(); it != flows.end(); ++it) {
			if (it->IsInvalid()) continue;
			StationID from = it->GetOrigin();
			uint32_t prev_count = 0;
			for (FlowStat::const_iterator flow_it = it->begin(); flow_it != it->end(); ++flow_it) {
				const uint32_t share = flow_it->first - prev_count;
				prev_count = flow_it->first;
				if (share == 0) continue;
				const StationID via = flow_it->second;

				/* R3R (第 617 轮): 本站有目的地键表（链路图线程算好）时，按
				 * 「终到哪里 → 经由哪里」的份额把本 (来源, 经由) 的流量摊到各目的地，
				 * 不再用原生的 flows 递归下一跳比例估算。 */
				if (dest_by_via != nullptr) {
					const CargoDataEntry *via_entry = dest_by_via->Retrieve(via);
					if (via_entry != nullptr && via_entry->GetCount() > 0) {
						uint remaining = share;
						for (CargoDataSet::iterator dest_it = via_entry->Begin(); dest_it != via_entry->End();) {
							CargoDataEntry &dest_entry = **dest_it;
							++dest_it;
							uint val;
							if (dest_it == via_entry->End()) {
								val = remaining;
							} else {
								val = std::min<uint>(remaining, DivideApprox(share * dest_entry.GetCount(), via_entry->GetCount()));
								remaining -= val;
							}
							this->ShowCargo(entry, cargo, from, via, dest_entry.GetStation(), val);
						}
						continue;
					}
				}

				const CargoDataEntry *source_dest = get_source_dest();
				const CargoDataEntry *source_entry = (source_dest != nullptr) ? source_dest->Retrieve(from) : nullptr;
				const CargoDataEntry *via_entry = (source_entry != nullptr) ? source_entry->Retrieve(via) : nullptr;
				if (via_entry == nullptr) {
					this->ShowCargo(entry, cargo, from, via, StationID::Invalid(), share);
					continue;
				}
				for (CargoDataSet::iterator dest_it = via_entry->Begin(); dest_it != via_entry->End(); ++dest_it) {
					CargoDataEntry &dest_entry = **dest_it;
					ShowCargo(entry, cargo, from, via, dest_entry.GetStation(), dest_entry.GetCount());
				}
			}
		}
	}

	/**
	 * Build up the cargo view for WAITING mode and a specific cargo.
	 * @param cargo Cargo to show.
	 * @param packets The current station's cargo list for that cargo.
	 * @param entry The CargoDataEntry to save the result in.
	 */
	void BuildCargoList(CargoType cargo, const StationCargoList &packets, CargoDataEntry *entry)
	{
		const CargoDataEntry *source_dest = this->cached_destinations.Retrieve(cargo);
		const CargoDataEntry *dest_by_via = nullptr;
		auto get_dest_by_via = [&]() -> const CargoDataEntry * {
			if (dest_by_via == nullptr) dest_by_via = this->GetDestByVia(cargo);
			return dest_by_via;
		};

		for (StationCargoList::ConstIterator it = packets.Packets()->begin(); it != packets.Packets()->end(); it++) {
			const CargoPacket *cp = *it;
			StationID next = it.GetKey();

			/* R3R (第 617 轮): 货包带有真实最终目的地 ⇒ 直接按它显示，不再用原生的
			 * 「下一跳比例」估算目的地。 */
			const StationID r3r_dest = cp->GetDestination();
			if (r3r_dest != StationID::Invalid()) {
				this->ShowCargo(entry, cargo, cp->GetFirstStation(), next, r3r_dest, cp->Count());
				continue;
			}

			/* R3R: 旧档/无目的地的货包 —— 站点有目的地键表（链路图线程算好）时，
			 * 按「终到 → 经由」的份额把本桶货包分摊到各自的地。 */
			const CargoDataEntry *dbv_entry = get_dest_by_via();
			if (dbv_entry != nullptr) {
				const CargoDataEntry *via_entry = dbv_entry->Retrieve(next);
				if (via_entry != nullptr && via_entry->GetCount() > 0) {
					uint remaining = cp->Count();
					for (CargoDataSet::iterator dest_it = via_entry->Begin(); dest_it != via_entry->End();) {
						CargoDataEntry &dest_entry = **dest_it;
						++dest_it;
						uint val;
						if (dest_it == via_entry->End()) {
							val = remaining;
						} else {
							val = std::min<uint>(remaining, DivideApprox(cp->Count() * dest_entry.GetCount(), via_entry->GetCount()));
							remaining -= val;
						}
						this->ShowCargo(entry, cargo, cp->GetFirstStation(), next, dest_entry.GetStation(), val);
					}
					continue;
				}
			}

			if (source_dest == nullptr) {
				this->RecalcDestinations(cargo);
				source_dest = this->cached_destinations.Retrieve(cargo);
			}
			const CargoDataEntry *source_entry = (source_dest != nullptr) ? source_dest->Retrieve(cp->GetFirstStation()) : nullptr;
			if (source_entry == nullptr) {
				this->ShowCargo(entry, cargo, cp->GetFirstStation(), next, StationID::Invalid(), cp->Count());
				continue;
			}

			const CargoDataEntry *via_entry = source_entry->Retrieve(next);
			if (via_entry == nullptr) {
				this->ShowCargo(entry, cargo, cp->GetFirstStation(), next, StationID::Invalid(), cp->Count());
				continue;
			}

			uint remaining = cp->Count();
			for (CargoDataSet::iterator dest_it = via_entry->Begin(); dest_it != via_entry->End();) {
				CargoDataEntry &dest_entry = **dest_it;

				/* Advance iterator here instead of in the for statement to test whether this is the last entry */
				++dest_it;

				uint val;
				if (dest_it == via_entry->End()) {
					/* Allocate all remaining waiting cargo to the last destination to avoid
					 * waiting cargo being "lost", and the displayed total waiting cargo
					 * not matching GoodsEntry::TotalCount() */
					val = remaining;
				} else {
					val = std::min<uint>(remaining, DivideApprox(cp->Count() * dest_entry.GetCount(), via_entry->GetCount()));
					remaining -= val;
				}
				this->ShowCargo(entry, cargo, cp->GetFirstStation(), next, dest_entry.GetStation(), val);
			}
		}
		this->ShowCargo(entry, cargo, NEW_STATION, NEW_STATION, NEW_STATION, packets.ReservedCount());
	}

	/**
	 * Build up the cargo view for all cargoes.
	 * @param entry The root cargo entry to save all results in.
	 * @param st The station to calculate the cargo view from.
	 */
	void BuildCargoList(CargoDataEntry *entry, const Station *st)
	{
		for (CargoType cargo : EnumRange(NUM_CARGO)) {
			if (this->current_mode == MODE_WAITING) {
				/* R3R (第 617 轮): 等待视图不再无条件触发 RecalcDestinations()；仅在确有
				 * 无目的地的旧货包且无 dest_flows 时才在 BuildCargoList() 内延迟估算。 */
				this->BuildCargoList(cargo, st->goods[cargo].ConstCargoList(), entry);
			} else {
				/* R3R (第 617 轮): 计划视图同样延迟估算；有 dest_flows 时不调用
				 * RecalcDestinations()（见 BuildFlowList()）。 */
				this->BuildFlowList(cargo, st->goods[cargo].ConstFlows(), entry);
			}
		}
	}

	/**
	 * Mark a specific row, characterized by its CargoDataEntry, as expanded.
	 * @param entry The row to be marked as expanded.
	 */
	void SetDisplayedRow(const CargoDataEntry &entry)
	{
		std::vector<StationID> stations;
		const CargoDataEntry *parent = entry.GetParent();
		if (parent->GetParent() == nullptr) {
			this->displayed_rows.push_back(RowDisplay(&this->expanded_rows, entry.GetCargo()));
			return;
		}

		StationID next = entry.GetStation();
		while (parent->GetParent()->GetParent() != nullptr) {
			stations.push_back(parent->GetStation());
			parent = parent->GetParent();
		}

		CargoType cargo = parent->GetCargo();
		CargoDataEntry *filter = this->expanded_rows.Retrieve(cargo);
		while (!stations.empty()) {
			filter = filter->Retrieve(stations.back());
			stations.pop_back();
		}

		this->displayed_rows.push_back(RowDisplay(filter, next));
	}

	/**
	 * Select the correct string for an entry referring to the specified station.
	 * @param station Station the entry is showing cargo for.
	 * @param here String to be shown if the entry refers to the same station as this station GUI belongs to.
	 * @param other_station String to be shown if the entry refers to a specific other station.
	 * @param any String to be shown if the entry refers to "any station".
	 * @return One of the three given strings or STR_STATION_VIEW_RESERVED, depending on what station the entry refers to.
	 */
	StringID GetEntryString(StationID station, StringID here, StringID other_station, StringID any) const
	{
		if (station == this->window_number) {
			return here;
		} else if (station == StationID::Invalid()) {
			return any;
		} else if (station == NEW_STATION) {
			return STR_STATION_VIEW_RESERVED;
		} else {
			return other_station;
		}
	}

	StringID GetGroupingString(Grouping grouping, StationID station) const
	{
		switch (grouping) {
			case GR_SOURCE: return this->GetEntryString(station, STR_STATION_VIEW_FROM_HERE, STR_STATION_VIEW_FROM, STR_STATION_VIEW_FROM_ANY);
			case GR_NEXT: return this->GetEntryString(station, STR_STATION_VIEW_VIA_HERE, STR_STATION_VIEW_VIA, STR_STATION_VIEW_VIA_ANY);
			case GR_DESTINATION: return this->GetEntryString(station, STR_STATION_VIEW_TO_HERE, STR_STATION_VIEW_TO, STR_STATION_VIEW_TO_ANY);
			default: NOT_REACHED();
		}
	}

	/**
	 * Determine if we need to show the special "non-stop" string.
	 * @param cd Entry we are going to show.
	 * @param station Station the entry refers to.
	 * @param column The "column" the entry will be shown in.
	 * @return either STR_STATION_VIEW_VIA or STR_STATION_VIEW_NONSTOP.
	 */
	StringID SearchNonStop(CargoDataEntry &cd, StationID station, int column)
	{
		assert(column < NUM_COLUMNS);
		CargoDataEntry *parent = cd.GetParent();
		for (int i = column - 1; i > 0; --i) {
			if (this->groupings[i] == GR_DESTINATION) {
				if (parent->GetStation() == station) {
					return STR_STATION_VIEW_NONSTOP;
				} else {
					return STR_STATION_VIEW_VIA;
				}
			}
			parent = parent->GetParent();
		}

		if (column < NUM_COLUMNS - 1 && this->groupings[column + 1] == GR_DESTINATION) {
			CargoDataSet::iterator begin = cd.Begin();
			CargoDataSet::iterator end = cd.End();
			if (begin != end && ++(cd.Begin()) == end && (*(begin))->GetStation() == station) {
				return STR_STATION_VIEW_NONSTOP;
			} else {
				return STR_STATION_VIEW_VIA;
			}
		}

		return STR_STATION_VIEW_VIA;
	}

	/**
	* Draw icons of waiting cargo.
	* @param cargo type of cargo
	* @param waiting number of waiting units
	* @param r Rect to draw within
	*/
	void DrawCargoIcons(CargoType cargo, uint waiting, const Rect &r) const
	{
		int width = ScaleSpriteTrad(10);
		uint num = std::min<uint>((waiting + (width / 2)) / width, r.Width() / width); // maximum is width / 10 icons so it won't overflow
		if (num == 0) return;

		SpriteID sprite = CargoSpec::Get(cargo)->GetCargoIcon();

		int x = _current_text_dir == TD_RTL ? r.left : r.right - num * width;
		int y = CentreBounds(r.top, r.bottom, this->cargo_icon_size.height);
		do {
			DrawSprite(sprite, PAL_NONE, x, y);
			x += width;
		} while (--num);
	}

	/**
	 * Draw the given cargo entries in the station GUI.
	 * @param entry Root entry for all cargo to be drawn.
	 * @param r Screen rectangle to draw into.
	 * @param pos Current row to be drawn to (counted down from 0 to -maxrows, same as vscroll->GetPosition()).
	 * @param maxrows Maximum row to be drawn.
	 * @param column Current "column" being drawn.
	 * @param cargo Current cargo being drawn (if cargo column has been passed).
	 * @return row (in "pos" counting) after the one we have last drawn to.
	 */
	int DrawEntries(CargoDataEntry &entry, const Rect &r, int pos, int maxrows, int column, CargoType cargo = INVALID_CARGO)
	{
		assert(column < NUM_COLUMNS);
		if (this->sortings[column] == CargoSortType::AsGrouping) {
			if (this->groupings[column] != GR_CARGO) {
				entry.Resort(CargoSortType::StationString, this->sort_orders[column]);
			}
		} else {
			entry.Resort(CargoSortType::Count, this->sort_orders[column]);
		}
		int text_y_offset = (this->line_height - GetCharacterHeight(FontSize::Normal)) / 2;
		for (CargoDataSet::iterator i = entry.Begin(); i != entry.End(); ++i) {
			CargoDataEntry &cd = **i;

			Grouping grouping = this->groupings[column];
			if (grouping == GR_CARGO) cargo = cd.GetCargo();
			bool auto_distributed = _settings_game.linkgraph.GetDistributionType(cargo) != DistributionType::Manual;

			if (pos > -maxrows && pos <= 0) {
				StringID str = STR_EMPTY;
				StationID station = StationID::Invalid();
				int y = r.top - pos * this->line_height;
				if (this->groupings[column] == GR_CARGO) {
					str = STR_STATION_VIEW_WAITING_CARGO;
					this->DrawCargoIcons(cd.GetCargo(), cd.GetCount(), Rect(r.left + this->expand_shrink_width, y, r.right - this->expand_shrink_width, y + this->line_height - 1));
				} else {
					if (!auto_distributed) grouping = GR_SOURCE;
					station = cd.GetStation();
					str = this->GetGroupingString(grouping, station);
					if (grouping == GR_NEXT && str == STR_STATION_VIEW_VIA) str = this->SearchNonStop(cd, station, column);

					if (pos == -this->scroll_to_row && Station::IsValidID(station)) {
						ScrollMainWindowToTile(Station::Get(station)->xy);
					}
				}

				bool rtl = _current_text_dir == TD_RTL;
				Rect text = r.Indent(column * WidgetDimensions::scaled.hsep_indent, rtl).Indent(this->expand_shrink_width, !rtl);
				Rect shrink = r.WithWidth(this->expand_shrink_width, !rtl);

				DrawString(text.left, text.right, y + text_y_offset, GetString(str, cargo, cd.GetCount(), station));

				if (column < NUM_COLUMNS - 1) {
					std::string_view sym;
					if (cd.GetNumChildren() > 0) {
						sym = "-";
					} else if (auto_distributed && str != STR_STATION_VIEW_RESERVED) {
						sym = "+";
					} else {
						/* Only draw '+' if there is something to be shown. */
						const GoodsEntry &ge = Station::Get(this->window_number)->goods[cargo];
						if (grouping == GR_CARGO && (ge.CargoReservedCount() > 0 || cd.HasTransfers())) {
							sym = "+";
						}
					}
					if (!sym.empty()) DrawString(shrink.left, shrink.right, y + text_y_offset, sym, TextColour::Yellow);
				}
				this->SetDisplayedRow(cd);
			}
			--pos;
			if ((auto_distributed || column == 0) && column < NUM_COLUMNS - 1) {
				pos = this->DrawEntries(cd, r, pos, maxrows, column + 1, cargo);
			}
		}
		return pos;
	}

	/**
	 * Draw accepted cargo in the #WID_SV_ACCEPT_RATING_LIST widget.
	 * @param r Rectangle of the widget.
	 * @return Number of lines needed for drawing the accepted cargo.
	 */
	int DrawAcceptedCargo(const Rect &r) const
	{
		const Station *st = Station::Get(this->window_number);
		Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);

		int bottom = DrawStringMultiLine(tr.left, tr.right, tr.top, INT32_MAX, GetString(STR_STATION_VIEW_ACCEPTS_CARGO, GetAcceptanceMask(st)));
		return CeilDiv(bottom - r.top - WidgetDimensions::scaled.framerect.top, GetCharacterHeight(FontSize::Normal));
	}

	/**
	 * Draw cargo ratings in the #WID_SV_ACCEPT_RATING_LIST widget.
	 * @param r Rectangle of the widget.
	 * @return Number of lines needed for drawing the cargo ratings.
	 */
	int DrawCargoRatings(const Rect &r)
	{
		const Station *st = Station::Get(this->window_number);
		bool rtl = _current_text_dir == TD_RTL;
		Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);

		if (st->town->exclusive_counter > 0) {
			tr.top = DrawStringMultiLine(tr, GetString(st->town->exclusivity == st->owner ? STR_STATION_VIEW_EXCLUSIVE_RIGHTS_SELF : STR_STATION_VIEW_EXCLUSIVE_RIGHTS_COMPANY, st->town->exclusivity));
			tr.top += WidgetDimensions::scaled.vsep_wide;
		}

		if (EconTime::UsingWallclockUnits()) {
			DrawString(tr, ReplaceWallclockMinutesUnit() ? STR_STATION_VIEW_SUPPLY_RATINGS_TITLE_PRODUCTION_INTERVAL : STR_STATION_VIEW_SUPPLY_RATINGS_TITLE_MINUTE);
		} else {
			DrawString(tr, STR_STATION_VIEW_SUPPLY_RATINGS_TITLE_MONTH);
		}
		tr.top += GetCharacterHeight(FontSize::Normal);

		this->ratings_list_y = tr.top;

		for (const CargoSpec *cs : _sorted_standard_cargo_specs) {
			const GoodsEntry *ge = &st->goods[cs->Index()];
			if (!ge->HasRating()) {
				if (!ge->IsSupplyAllowed()) {
					Rect rating_rect = tr.Indent(WidgetDimensions::scaled.hsep_indent, rtl);
					int x = DrawString(rating_rect, cs->name, TextColour::White);
					if (x != 0) {
						int line_y = rating_rect.top + (GetCharacterHeight(FontSize::Normal) / 2) - 1;
						GfxDrawLine(rating_rect.left, line_y, x, line_y, PC_WHITE, 1);
					}
					tr.top += GetCharacterHeight(FontSize::Normal);
				}
				continue;
			}

			const LinkGraph *lg = LinkGraph::GetIfValid(ge->link_graph);

			Rect rating_rect = tr.Indent(WidgetDimensions::scaled.hsep_indent, rtl);
			int x = DrawString(rating_rect, GetString(STR_STATION_VIEW_CARGO_SUPPLY_RATING,
					cs->name,
					lg != nullptr ? lg->Monthly((*lg)[ge->node].Supply()) : 0,
					STR_CARGO_RATING_APPALLING + (ge->rating >> 5),
					ToPercent8(ge->rating)));
			if (!ge->IsSupplyAllowed() && x != 0) {
				int line_y = rating_rect.top + (GetCharacterHeight(FontSize::Normal) / 2) - 1;
				GfxDrawLine(rating_rect.left, line_y, x, line_y, PC_WHITE, 1);
			}
			tr.top += GetCharacterHeight(FontSize::Normal);
		}
		return CeilDiv(tr.top - r.top - WidgetDimensions::scaled.framerect.top, GetCharacterHeight(FontSize::Normal));
	}

	/**
	 * Expand or collapse a specific row.
	 * @param filter Parent of the row.
	 * @param next ID pointing to the row.
	 */
	template <class Tid>
	void HandleCargoWaitingClick(CargoDataEntry *filter, Tid next)
	{
		if (filter->Retrieve(next) != nullptr) {
			filter->Remove(next);
		} else {
			filter->InsertOrRetrieve(next);
		}
	}

	/**
	 * Handle a click on a specific row in the cargo view.
	 * @param row Row being clicked.
	 */
	void HandleCargoWaitingClick(int row)
	{
		if (row < 0 || (uint)row >= this->displayed_rows.size()) return;
		if (_ctrl_pressed) {
			this->scroll_to_row = row;
		} else {
			RowDisplay &display = this->displayed_rows[row];
			if (display.filter == &this->expanded_rows) {
				this->HandleCargoWaitingClick<CargoType>(display.filter, display.next_cargo);
			} else {
				this->HandleCargoWaitingClick<StationID>(display.filter, display.next_station);
			}
		}
		this->SetWidgetDirty(WID_SV_WAITING);
		this->SetWidgetDirty(WID_SV_SCROLLBAR);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		Window *w = FindWindowByClass(WindowClass::QueryString);

		switch (widget) {
			case WID_SV_WAITING:
				this->HandleCargoWaitingClick(this->vscroll->GetScrolledRowFromWidget(pt.y, this, WID_SV_WAITING, WidgetDimensions::scaled.framerect.top) - this->vscroll->GetPosition());
				break;

			case WID_SV_CATCHMENT:
				SetViewportCatchmentStation(Station::Get(this->window_number), !this->IsWidgetLowered(WID_SV_CATCHMENT));

				if (w != nullptr && this->IsWidgetLowered(WID_SV_CATCHMENT)) {
					if (w->parent->window_class == WindowClass::StationView && w->IsWidgetLowered(WID_QS_MOVE)) SetViewportStationRect(Station::Get(w->parent->window_number), true);
					if (w->parent->window_class == WindowClass::WaypointView && w->IsWidgetLowered(WID_QS_MOVE)) SetViewportWaypointRect(Waypoint::Get(w->parent->window_number), true);
				}
				break;

			case WID_SV_LOCATION:
				if (_ctrl_pressed) {
					ShowExtraViewportWindow(Station::Get(this->window_number)->xy);
				} else {
					ScrollMainWindowToTile(Station::Get(this->window_number)->xy);
				}
				break;

			case WID_SV_ACCEPTS_RATINGS: {
				/* Swap between 'accepts' and 'ratings' view. */
				int height_change;
				NWidgetCore *nwi = this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS);
				if (this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS)->GetString() == STR_STATION_VIEW_RATINGS_BUTTON) {
					nwi->SetStringTip(STR_STATION_VIEW_ACCEPTS_BUTTON, STR_STATION_VIEW_ACCEPTS_TOOLTIP); // Switch to accepts view.
					height_change = this->rating_lines - this->accepts_lines;
				} else {
					nwi->SetStringTip(STR_STATION_VIEW_RATINGS_BUTTON, STR_STATION_VIEW_RATINGS_TOOLTIP); // Switch to ratings view.
					height_change = this->accepts_lines - this->rating_lines;
				}
				this->ReInit(0, height_change * GetCharacterHeight(FontSize::Normal));
				break;
			}

			case WID_SV_RENAME:
				if (_ctrl_pressed) {
					this->ToggleWidgetLoweredState(widget);
					this->SetWidgetDirty(widget);
					if (this->IsWidgetLowered(widget)) {
						this->place_object_active = true;
						SetObjectToPlaceWnd(ANIMCURSOR_PICKSTATION, PAL_NONE, HT_RECT, this);
					} else {
						ResetObjectToPlace();
					}
					break;
				}
				ResetObjectToPlace();
				this->HandleButtonClick(widget);
				ShowQueryString(GetString(STR_STATION_NAME, this->window_number), STR_STATION_VIEW_EDIT_STATION_SIGN, MAX_LENGTH_STATION_NAME_CHARS,
						this, CS_ALPHANUMERAL, {QueryStringFlag::EnableDefault, QueryStringFlag::LengthIsInChars, QueryStringFlag::EnableMove});
				break;

			case WID_SV_CLOSE_AIRPORT:
				Command<Commands::OpenCloseAirport>::Post(this->window_number);
				break;

			case WID_SV_TRAINS:   // Show list of scheduled trains to this station
			case WID_SV_ROADVEHS: // Show list of scheduled road-vehicles to this station
			case WID_SV_SHIPS:    // Show list of scheduled ships to this station
			case WID_SV_PLANES: { // Show list of scheduled aircraft to this station
				Owner owner = Station::Get(this->window_number)->owner;
				ShowVehicleListWindow(owner, (VehicleType)(widget - WID_SV_TRAINS), (StationID)this->window_number);
				break;
			}

			case WID_SV_SORT_BY: {
				/* The initial selection is composed of current mode and
				 * sorting criteria for columns 1, 2, and 3. Column 0 is always
				 * sorted by cargo type. The others can theoretically be sorted
				 * by different things but there is no UI for that. */
				ShowDropDownMenu(this, StationViewWindow::sort_names,
						this->current_mode * 2 + (this->sortings[1] == CargoSortType::Count ? 1 : 0),
						WID_SV_SORT_BY, 0, 0);
				break;
			}

			case WID_SV_GROUP_BY: {
				ShowDropDownMenu(this, StationViewWindow::group_names, this->grouping_index, WID_SV_GROUP_BY, 0, 0);
				break;
			}

			case WID_SV_SORT_ORDER: { // flip sorting method asc/desc
				this->SelectSortOrder(this->sort_orders[1] == SO_ASCENDING ? SO_DESCENDING : SO_ASCENDING);
				this->SetTimeout();
				this->LowerWidget(WID_SV_SORT_ORDER);
				break;
			}

			case WID_SV_HISTORY: {
				ShowStationCargo((StationID)this->window_number);
				break;
			}

			case WID_SV_R3R_YARDS: {
				ShowStationYardWindow((StationID)this->window_number);
				break;
			}

			case WID_SV_DEPARTURES: {
				ShowDeparturesWindow((StationID)this->window_number);
				break;
			}

			case WID_SV_ACCEPT_RATING_LIST: {
				if (this->owner != _local_company || !_ctrl_pressed || this->GetWidget<NWidgetCore>(WID_SV_ACCEPTS_RATINGS)->GetString() == STR_STATION_VIEW_RATINGS_BUTTON) break;
				int row = this->GetRowFromWidget(pt.y, WID_SV_ACCEPT_RATING_LIST, WidgetDimensions::scaled.framerect.top, GetCharacterHeight(FontSize::Normal));
				if (row < 1) break;
				const Station *st = Station::Get(this->window_number);
				for (const CargoSpec *cs : _sorted_standard_cargo_specs) {
					const GoodsEntry *ge = &st->goods[cs->Index()];
					if (!ge->HasRating() && ge->IsSupplyAllowed()) continue;
					if (row == 1) {
						Command<Commands::SetStationCargoAllowedSupply>::Post(STR_ERROR_CAN_T_DO_THIS, this->window_number, cs->Index(), !ge->IsSupplyAllowed());
					}
					row--;
				}
				break;
			}
		}
	}

	void OnPlaceObject(Point pt, TileIndex tile) override
	{
		if (IsTileType(tile, TileType::Station)) {
			Command<Commands::ExchangeStationNames>::Post(STR_ERROR_CAN_T_EXCHANGE_STATION_NAMES, this->window_number, GetStationIndex(tile));
			ResetObjectToPlace();
		}
	}

	void OnPlaceObjectAbort() override
	{
		this->place_object_active = false;
		this->RaiseWidget(WID_SV_RENAME);
		this->SetWidgetDirty(WID_SV_RENAME);
	}

	void OnTimeout() override
	{
		if (!this->place_object_active) {
			this->RaiseWidget(WID_SV_RENAME);
			this->SetWidgetDirty(WID_SV_RENAME);
		}
	}

	/**
	 * Select a new sort order for the cargo view.
	 * @param order New sort order.
	 */
	void SelectSortOrder(SortOrder order)
	{
		this->sort_orders[1] = this->sort_orders[2] = this->sort_orders[3] = order;
		_settings_client.gui.station_gui_sort_order = this->sort_orders[1];
		this->SetDirty();
	}

	/**
	 * Select a new sort criterium for the cargo view.
	 * @param index Row being selected in the sort criteria drop down.
	 */
	void SelectSortBy(int index)
	{
		_settings_client.gui.station_gui_sort_by = index;
		switch (StationViewWindow::sort_names[index].base()) {
			case STR_STATION_VIEW_WAITING_STATION.base():
				this->current_mode = MODE_WAITING;
				this->sortings[1] = this->sortings[2] = this->sortings[3] = CargoSortType::AsGrouping;
				break;
			case STR_STATION_VIEW_WAITING_AMOUNT.base():
				this->current_mode = MODE_WAITING;
				this->sortings[1] = this->sortings[2] = this->sortings[3] = CargoSortType::Count;
				break;
			case STR_STATION_VIEW_PLANNED_STATION.base():
				this->current_mode = MODE_PLANNED;
				this->sortings[1] = this->sortings[2] = this->sortings[3] = CargoSortType::AsGrouping;
				break;
			case STR_STATION_VIEW_PLANNED_AMOUNT.base():
				this->current_mode = MODE_PLANNED;
				this->sortings[1] = this->sortings[2] = this->sortings[3] = CargoSortType::Count;
				break;
			default:
				NOT_REACHED();
		}
		/* Display the current sort variant */
		this->GetWidget<NWidgetCore>(WID_SV_SORT_BY)->SetString(StationViewWindow::sort_names[index]);
		this->SetDirty();
	}

	/**
	 * Select a new grouping mode for the cargo view.
	 * @param index Row being selected in the grouping drop down.
	 */
	void SelectGroupBy(int index)
	{
		this->grouping_index = index;
		_settings_client.gui.station_gui_group_order = index;
		this->GetWidget<NWidgetCore>(WID_SV_GROUP_BY)->SetString(StationViewWindow::group_names[index]);
		switch (StationViewWindow::group_names[index].base()) {
			case STR_STATION_VIEW_GROUP_S_V_D.base():
				this->groupings[1] = GR_SOURCE;
				this->groupings[2] = GR_NEXT;
				this->groupings[3] = GR_DESTINATION;
				break;
			case STR_STATION_VIEW_GROUP_S_D_V.base():
				this->groupings[1] = GR_SOURCE;
				this->groupings[2] = GR_DESTINATION;
				this->groupings[3] = GR_NEXT;
				break;
			case STR_STATION_VIEW_GROUP_V_S_D.base():
				this->groupings[1] = GR_NEXT;
				this->groupings[2] = GR_SOURCE;
				this->groupings[3] = GR_DESTINATION;
				break;
			case STR_STATION_VIEW_GROUP_V_D_S.base():
				this->groupings[1] = GR_NEXT;
				this->groupings[2] = GR_DESTINATION;
				this->groupings[3] = GR_SOURCE;
				break;
			case STR_STATION_VIEW_GROUP_D_S_V.base():
				this->groupings[1] = GR_DESTINATION;
				this->groupings[2] = GR_SOURCE;
				this->groupings[3] = GR_NEXT;
				break;
			case STR_STATION_VIEW_GROUP_D_V_S.base():
				this->groupings[1] = GR_DESTINATION;
				this->groupings[2] = GR_NEXT;
				this->groupings[3] = GR_SOURCE;
				break;
		}
		this->SetDirty();
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		if (widget == WID_SV_SORT_BY) {
			this->SelectSortBy(index);
		} else {
			this->SelectGroupBy(index);
		}
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value()) return;

		Command<Commands::RenameStation>::Post(STR_ERROR_CAN_T_RENAME_STATION, this->window_number, _ctrl_pressed, *str);
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_SV_WAITING, WidgetDimensions::scaled.framerect.Vertical());
	}

	/**
	 * Some data on this window has become invalid. Invalidate the cache for the given cargo if necessary.
	 * @param data Information about the changed data. If it's a valid cargo type, invalidate the cargo data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (gui_scope) {
			if (data >= 0 && data < NUM_CARGO) {
				this->cached_destinations.Remove((CargoType)data);
				this->cached_dest_by_via.Remove((CargoType)data);
			} else {
				this->ReInit();
			}
		}
	}

	bool IsNewGRFInspectable() const override
	{
		return ::IsNewGRFInspectable(GrfSpecFeature::FakeStationStruct, this->window_number);
	}

	void ShowNewGRFInspectWindow() const override
	{
		::ShowNewGRFInspectWindow(GrfSpecFeature::FakeStationStruct, this->window_number);
	}
};

static WindowDesc _station_view_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "view_station", 249, 117,
	WindowClass::StationView, WindowClass::None,
	{},
	_nested_station_view_widgets
);

/**
 * Opens StationViewWindow for given station
 *
 * @param station station which window should be opened
 */
void ShowStationViewWindow(StationID station)
{
	AllocateWindowDescFront<StationViewWindow>(_station_view_desc, station);
}

/** Struct containing TileIndex and StationID */
struct TileAndStation {
	TileIndex tile;    ///< TileIndex
	StationID station; ///< StationID
};

static std::vector<TileAndStation> _deleted_stations_nearby;
static std::vector<StationID> _stations_nearby_list;

/**
 * Add station on this tile to _stations_nearby_list if it's fully within the
 * station spread.
 * @param tile Tile just being checked
 * @param ctx Pointer to TileArea context
 * @tparam T the station filter type
 */
template <class T>
static void AddNearbyStation(TileIndex tile, TileArea *ctx)
{
	/* First check if there were deleted stations here */
	for (auto it = _deleted_stations_nearby.begin(); it != _deleted_stations_nearby.end(); /* nothing */) {
		if (it->tile == tile) {
			_stations_nearby_list.push_back(it->station);
			it = _deleted_stations_nearby.erase(it);
		} else {
			++it;
		}
	}

	/* Check if own station and if we stay within station spread */
	if (!IsTileType(tile, TileType::Station)) return;

	StationID sid = GetStationIndex(tile);

	/* This station is (likely) a waypoint */
	if (!T::IsValidID(sid)) return;

	BaseStation *st = BaseStation::Get(sid);
	if (st->owner != _local_company || std::ranges::find(_stations_nearby_list, sid) != _stations_nearby_list.end()) return;

	if (st->rect.BeforeAddRect(ctx->tile, ctx->w, ctx->h, StationRect::ADD_TEST).Succeeded()) {
		_stations_nearby_list.push_back(sid);
	}
}

/**
 * Circulate around the to-be-built station to find stations we could join.
 * Make sure that only stations are returned where joining wouldn't exceed
 * station spread and are our own station.
 * @param ta Base tile area of the to-be-built station
 * @param distant_join Search for adjacent stations (false) or stations fully
 *                     within station spread
 * @tparam T the station filter type, for stations to look for
 */
template <class T>
static void FindStationsNearby(TileArea ta, bool distant_join)
{
	TileArea ctx = ta;

	_stations_nearby_list.clear();
	_stations_nearby_list.push_back(NEW_STATION);
	_deleted_stations_nearby.clear();

	/* Look for deleted stations */
	for (const BaseStation *st : BaseStation::Iterate()) {
		if (T::IsValidBaseStation(st) && !st->IsInUse() && st->owner == _local_company) {
			/* Include only within station spread (yes, it is strictly less than) */
			if (std::max(DistanceMax(ta.tile, st->xy), DistanceMax(TileAddXY(ta.tile, ta.w - 1, ta.h - 1), st->xy)) < _settings_game.station.station_spread) {
				_deleted_stations_nearby.emplace_back(st->xy, st->index);

				/* Add the station when it's within where we're going to build */
				if (IsInsideBS(TileX(st->xy), TileX(ctx.tile), ctx.w) &&
						IsInsideBS(TileY(st->xy), TileY(ctx.tile), ctx.h)) {
					AddNearbyStation<T>(st->xy, &ctx);
				}
			}
		}
	}

	/* Add stations that are within station tile area. Stations do not have to occupy all tiles */
	for (auto t : ta) {
		AddNearbyStation<T>(t, &ctx);
	}

	/* Only search tiles where we have a chance to stay within the station spread.
	 * The complete check needs to be done in the callback as we don't know the
	 * extent of the found station, yet. */
	if (distant_join && std::min(ta.w, ta.h) >= _settings_game.station.station_spread) return;
	uint max_dist = distant_join ? _settings_game.station.station_spread - std::min(ta.w, ta.h) : 1;

	for (auto tile : SpiralTileSequence(TileAddByDir(ctx.tile, Direction::N), max_dist, ta.w, ta.h)) {
		AddNearbyStation<T>(tile, &ctx);
	}
}

static constexpr std::initializer_list<NWidgetPart> _nested_select_station_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::DarkGreen),
		NWidget(WWT_CAPTION, Colours::DarkGreen, WID_JS_CAPTION), SetStringTip(STR_JOIN_STATION_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_DEFSIZEBOX, Colours::DarkGreen),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::DarkGreen, WID_JS_PANEL), SetResize(1, 0), SetScrollbar(WID_JS_SCROLLBAR), EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_VSCROLLBAR, Colours::DarkGreen, WID_JS_SCROLLBAR),
			NWidget(WWT_RESIZEBOX, Colours::DarkGreen),
		EndContainer(),
	EndContainer(),
};

/**
 * Window for selecting stations/waypoints to (distant) join to.
 * @tparam T The type of station to join with
 */
template <class T>
struct SelectStationWindow : Window {
	StationPickerCmdProc select_station_proc{};
	TileArea area{}; ///< Location of new station
	Scrollbar *vscroll = nullptr;

	SelectStationWindow(WindowDesc &desc, TileArea ta, StationPickerCmdProc&& proc) :
		Window(desc),
		select_station_proc(std::move(proc)),
		area(ta)
	{
		this->invalidation_policy = WindowInvalidationPolicy::QueueSingle;
		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_JS_SCROLLBAR);
		this->GetWidget<NWidgetCore>(WID_JS_CAPTION)->SetString(T::IsWaypoint() ? STR_JOIN_WAYPOINT_CAPTION : STR_JOIN_STATION_CAPTION);
		this->FinishInitNested(0);
		this->OnInvalidateData(0);

		_thd.freeze = true;
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		SetViewportCatchmentSpecializedStation<typename T::StationType>(nullptr, true);

		_thd.freeze = false;
		this->Window::Close();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_JS_PANEL) return;

		/* Determine the widest string */
		Dimension d = GetStringBoundingBox(T::IsWaypoint() ? STR_JOIN_WAYPOINT_CREATE_SPLIT_WAYPOINT : STR_JOIN_STATION_CREATE_SPLIT_STATION);
		for (const auto &station : _stations_nearby_list) {
			if (station == NEW_STATION) continue;
			const BaseStation *st = BaseStation::Get(station);
			d = maxdim(d, GetStringBoundingBox(T::IsWaypoint()
				? GetString(STR_STATION_LIST_WAYPOINT, st->index)
				: GetString(STR_STATION_LIST_STATION, st->index, st->facilities)));
		}

		fill.height = resize.height = d.height;
		d.height *= 5;
		d.width += padding.width;
		d.height += padding.height;
		size = d;
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_JS_PANEL) return;

		Rect tr = r.Shrink(WidgetDimensions::scaled.framerect);
		auto [first, last] = this->vscroll->GetVisibleRangeIterators(_stations_nearby_list);
		for (auto it = first; it != last; ++it, tr.top += this->resize.step_height) {
			if (*it == NEW_STATION) {
				DrawString(tr, T::IsWaypoint() ? STR_JOIN_WAYPOINT_CREATE_SPLIT_WAYPOINT : STR_JOIN_STATION_CREATE_SPLIT_STATION);
			} else {
				const BaseStation *st = BaseStation::Get(*it);
				DrawString(tr, T::IsWaypoint()
					? GetString(STR_STATION_LIST_WAYPOINT, st->index)
					: GetString(STR_STATION_LIST_STATION, st->index, st->facilities));
			}
		}

	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_JS_PANEL) return;

		auto it = this->vscroll->GetScrolledItemFromWidget(_stations_nearby_list, pt.y, this, WID_JS_PANEL, WidgetDimensions::scaled.framerect.top);
		if (it == _stations_nearby_list.end()) return;

		/* Execute stored Command */
		this->select_station_proc(false, *it);

		/* Close Window; this might cause double frees! */
		CloseWindowById(WindowClass::JoinStation, 0);
	}

	void OnRealtimeTick([[maybe_unused]] uint delta_ms) override
	{
		if (_thd.dirty & 2) {
			_thd.dirty &= ~2;
			this->SetDirty();
		}
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_JS_PANEL, WidgetDimensions::scaled.framerect.Vertical());
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (!gui_scope) return;
		FindStationsNearby<T>(this->area, true);
		this->vscroll->SetCount(_stations_nearby_list.size());
		this->SetDirty();
	}

	void OnMouseOver([[maybe_unused]] Point pt, WidgetID widget) override
	{
		if (widget != WID_JS_PANEL) {
			SetViewportCatchmentSpecializedStation<typename T::StationType>(nullptr, true);
			return;
		}

		/* Show coverage area of station under cursor */
		auto it = this->vscroll->GetScrolledItemFromWidget(_stations_nearby_list, pt.y, this, WID_JS_PANEL, WidgetDimensions::scaled.framerect.top);
		const typename T::StationType *st = it == _stations_nearby_list.end() || *it == NEW_STATION ? nullptr : T::StationType::Get(*it);
		SetViewportCatchmentSpecializedStation<typename T::StationType>(st, true);
	}
};

static WindowDesc _select_station_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "build_station_join", 200, 180,
	WindowClass::JoinStation, WindowClass::None,
	WindowDefaultFlag::Construction,
	_nested_select_station_widgets
);


/**
 * Check whether we need to show the station selection window.
 * @param proc Callback to check whether we can build.
 * @return whether we need to show the station selection window.
 */
static bool StationJoinerNeeded(const StationPickerCmdProc &proc)
{
	/* Only show selection if distant join is enabled in the settings */
	if (!_settings_game.station.distant_join_stations) return false;

	/* If a window is already opened and we didn't ctrl-click,
	 * return true (i.e. just flash the old window) */
	Window *selection_window = FindWindowById(WindowClass::JoinStation, 0);
	if (selection_window != nullptr) {
		/* Abort current distant-join and start new one */
		selection_window->Close();
		UpdateTileSelection();
	}

	/* only show the popup, if we press ctrl */
	if (!_ctrl_pressed) return false;

	/* Now check if we could build there */
	return proc(true, StationID::Invalid());
}

/**
 * Show the station selection window when needed. If not, build the station.
 * @param ta Area to build the station in
 * @param proc Callback to check whether we can build.
 * @tparam T the class to find stations for
 */
template <class T>
void ShowSelectBaseStationIfNeeded(TileArea ta, StationPickerCmdProc&& proc)
{
	if (StationJoinerNeeded(proc)) {
		if (!_settings_client.gui.persistent_buildingtools) ResetObjectToPlace();
		FindStationsNearby<T>(ta, false);
		new SelectStationWindow<T>(_select_station_desc, ta, std::move(proc));
	} else {
		proc(false, StationID::Invalid());
	}
}

/**
 * Show the station selection window when needed. If not, build the station.
 * @param ta Area to build the station in
 * @param proc Function called to execute the build command.
 */
void ShowSelectStationIfNeeded(TileArea ta, StationPickerCmdProc proc)
{
	ShowSelectBaseStationIfNeeded<StationTypeFilter>(ta, std::move(proc));
}

/**
 * Show the rail waypoint selection window when needed. If not, build the waypoint.
 * @param ta Area to build the waypoint in
 * @param proc Function called to execute the build command.
 */
void ShowSelectRailWaypointIfNeeded(TileArea ta, StationPickerCmdProc proc)
{
	ShowSelectBaseStationIfNeeded<RailWaypointTypeFilter>(ta, std::move(proc));
}

/**
 * Show the road waypoint selection window when needed. If not, build the waypoint.
 * @param ta Area to build the waypoint in
 * @param proc Function called to execute the build command.
 */
void ShowSelectRoadWaypointIfNeeded(TileArea ta, StationPickerCmdProc proc)
{
	ShowSelectBaseStationIfNeeded<RoadWaypointTypeFilter>(ta, std::move(proc));
}

static constexpr NWidgetPart _nested_station_rating_tooltip_widgets[] = {
	NWidget(WWT_PANEL, Colours::Grey, WID_TT_BACKGROUND), SetMinimalSize(64, 32), EndContainer(),
};

static WindowDesc _station_rating_tooltip_desc(__FILE__, __LINE__,
	WindowPosition::Manual, nullptr, 0, 0,
	WindowClass::StationRatingTooltip, WindowClass::None,
	{},
	_nested_station_rating_tooltip_widgets
	);

bool GetNewGrfRating(const Station *st, const CargoSpec *cs, const GoodsEntry *ge, int *new_grf_rating);
int GetSpeedRating(const GoodsEntry *ge);
int GetWaitTimeRating(const CargoSpec *cs, const GoodsEntry *ge);
int GetWaitingCargoRating(const Station *st, const GoodsEntry *ge);
int GetStatueRating(const Station *st);
int GetVehicleAgeRating(const GoodsEntry *ge);

static const TextColour _rate_colours[] = { TextColour::Orange, TextColour::Gold, TextColour::Yellow, TextColour::Green };

struct StationRatingTooltipWindow : public Window
{
private:
	const Station *st;
	const CargoSpec *cs;
	bool newgrf_rating_used = false;

	static const uint RATING_TOOLTIP_MAX_LINES = 9;
	static const uint RATING_TOOLTIP_NEWGRF_INDENT = 20;

public:
	std::string data[RATING_TOOLTIP_MAX_LINES + 1]{};

	StationRatingTooltipWindow(Window *parent, const Station *st, const CargoSpec *cs) : Window(_station_rating_tooltip_desc), st(st), cs(cs)
	{
		this->parent = parent;
		this->InitNested();
		this->flags.Reset(WindowFlag::WhiteBorder);
	}

	Point OnInitialPosition(int16_t sm_width, int16_t sm_height, int window_number) override
	{
		const int scr_top = GetMainViewTop() + 2;
		const int scr_bot = GetMainViewBottom() - 2;

		Point pt {};
		pt.y = Clamp(_cursor.pos.y + _cursor.total_size.y + _cursor.total_offs.y + 5, scr_top, scr_bot);
		if (pt.y + sm_height > scr_bot) pt.y = std::min(_cursor.pos.y + _cursor.total_offs.y - 5, scr_bot) - sm_height;
		pt.x = sm_width >= _screen.width ? 0 : Clamp(_cursor.pos.x - (sm_width >> 1), 0, _screen.width - sm_width);

		return pt;
	}

	static int RoundRating(const int rating) {
		return RoundDivSU(rating * 101, 256);
	}

	void OnInit() override
	{
		const GoodsEntry *ge = &this->st->goods[this->cs->Index()];

		this->data[0] = GetString(STR_STATION_RATING_TOOLTIP_RATING_DETAILS, this->cs->name);

		if (!ge->HasRating()) {
			this->data[1] = {};
			return;
		}

		uint line_nr = 1;

		/* Calculate target rating. */
		bool skip = false;
		int total_rating = 0;

		const bool detailed = _settings_client.gui.station_rating_tooltip_mode == SRTM_DETAILED;

		auto to_display_speed = [&](uint speed) -> uint {
			switch (ge->last_vehicle_type) {
				case VehicleType::Ship:
					return speed / 2;

				case VehicleType::Aircraft:
					/* Undo conversion in GetSpeedOldUnits */
					return (speed * 128) / 10;

				default:
					return speed;
			}
		};

		auto get_vtype_rating_str = [](VehicleType vt) -> StringID {
			switch (vt) {
				case VehicleType::Train:
					return STR_STATION_RATING_TOOLTIP_TRAIN;
				case VehicleType::Road:
					return STR_STATION_RATING_TOOLTIP_ROAD_VEHICLE;
				case VehicleType::Ship:
					return STR_STATION_RATING_TOOLTIP_SHIP;
				case VehicleType::Aircraft:
					return STR_STATION_RATING_TOOLTIP_AIRCRAFT;
				default:
					return STR_STATION_RATING_TOOLTIP_INVALID;
			}
		};

		if (_cheats.station_rating.value) {
			total_rating = 255;
			skip = true;
			this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_USING_CHEAT);
			line_nr++;
		} else if (cs->callback_mask.Test(CargoCallbackMask::StationRatingCalc)) {
			int new_grf_rating;
			this->newgrf_rating_used = GetNewGrfRating(st, cs, ge, &new_grf_rating);

			if (this->newgrf_rating_used) {
				skip = true;
				total_rating += new_grf_rating;
				new_grf_rating = RoundRating(new_grf_rating);

				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_NEWGRF_RATING, STR_STATION_RATING_TOOLTIP_NEWGRF_RATING_0 + (new_grf_rating <= 0 ? 0 : 1), new_grf_rating);
				line_nr++;

				const uint last_speed = ge->HasVehicleEverTriedLoading() && ge->IsSupplyAllowed() ? ge->last_speed : 0xFF;
				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_NEWGRF_SPEED, last_speed == 0xFF ? STR_STATION_RATING_TOOLTIP_AT_LEAST_VELOCITY : STR_JUST_VELOCITY, to_display_speed(last_speed), get_vtype_rating_str(ge->last_vehicle_type));
				line_nr++;

				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_NEWGRF_WAITUNITS, std::min(ge->max_waiting_cargo, 0xFFFFu));
				line_nr++;

				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_NEWGRF_WAITTIME, (ge->time_since_pickup * STATION_RATING_TICKS) / DAY_TICKS);
				line_nr++;
			}
		}

		if (!skip) {
			/* Speed */
			{
				const auto speed_rating = GetSpeedRating(ge);
				const auto rounded_speed_rating = RoundRating(speed_rating);

				TextColour colour;
				if (ge->last_speed == 255) {
					colour = TextColour::Green;
				} else if (rounded_speed_rating == 0) {
					colour = TextColour::Red;
				} else {
					colour = _rate_colours[std::min(3, speed_rating / 42)];
				}
				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_SPEED,
						detailed ? STR_STATION_RATING_MAX_PERCENTAGE : STR_EMPTY,
						17,
						colour,
						ge->last_speed == 0xFF ? STR_STATION_RATING_TOOLTIP_AT_LEAST_VELOCITY : STR_JUST_VELOCITY,
						to_display_speed(ge->last_speed),
						detailed ? STR_STATION_RATING_PERCENTAGE_COMMA : STR_EMPTY,
						rounded_speed_rating,
						get_vtype_rating_str(ge->last_vehicle_type));
				line_nr++;

				total_rating += speed_rating;
			}

			/* Wait time */
			{
				const auto wait_time_rating = GetWaitTimeRating(cs, ge);

				TextColour wait_time_stage = TextColour::Red;

				if (wait_time_rating >= 130) {
					wait_time_stage = TextColour::Green;
				} else if (wait_time_rating >= 95) {
					wait_time_stage = TextColour::Yellow;
				} else if (wait_time_rating >= 50) {
					wait_time_stage = TextColour::Gold;
				} else if (wait_time_rating >= 25) {
					wait_time_stage = TextColour::Orange;
				}

				this->data[line_nr] = GetString((ge->last_vehicle_type == VehicleType::Ship) ? STR_STATION_RATING_TOOLTIP_WAITTIME_SHIP : STR_STATION_RATING_TOOLTIP_WAITTIME,
						detailed ? STR_STATION_RATING_MAX_PERCENTAGE : STR_EMPTY,
						51,
						STR_STATION_RATING_TOOLTIP_WAITTIME_VALUE,
						wait_time_stage,
						(ge->time_since_pickup * STATION_RATING_TICKS) / DAY_TICKS,
						detailed ? STR_STATION_RATING_PERCENTAGE_COMMA : STR_EMPTY,
						RoundRating(wait_time_rating));
				line_nr++;

				total_rating += wait_time_rating;
			}

			/* Waiting cargo */
			{
				const auto cargo_rating = GetWaitingCargoRating(st, ge);

				TextColour wait_units_stage = TextColour::Red;

				if (cargo_rating >= 40) {
					wait_units_stage = TextColour::Green;
				} else if (cargo_rating >= 30) {
					wait_units_stage = TextColour::Yellow;
				} else if (cargo_rating >= 0) {
					wait_units_stage = TextColour::Gold;
				} else if (cargo_rating >= -35) {
					wait_units_stage = TextColour::Orange;
				}

				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_WAITUNITS,
						detailed ? STR_STATION_RATING_MAX_PERCENTAGE_COMMA : STR_EMPTY,
						16,
						wait_units_stage,
						ge->max_waiting_cargo,
						detailed ? STR_STATION_RATING_PERCENTAGE_COMMA : STR_EMPTY,
						RoundRating(cargo_rating));
				line_nr++;

				total_rating += cargo_rating;
			}
		}

		if (!_cheats.station_rating.value) {
			/* Statue */
			const auto statue_rating = GetStatueRating(st);
			if (statue_rating > 0 || detailed) {
				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_STATUE,
						detailed ? STR_STATION_RATING_MAX_PERCENTAGE : STR_EMPTY,
						10,
						(statue_rating > 0) ? STR_STATION_RATING_TOOLTIP_STATUE_YES : STR_STATION_RATING_TOOLTIP_STATUE_NO,
						detailed ? STR_STATION_RATING_PERCENTAGE_COMMA : STR_EMPTY,
						(statue_rating > 0) ? 10 : 0);
				line_nr++;

				total_rating += statue_rating;
			}

			/* Vehicle age */
			{
				const auto age_rating = GetVehicleAgeRating(ge);

				TextColour age_stage = TextColour::Orange;

				if (age_rating >= 33) {
					age_stage = TextColour::Green;
				} else if (age_rating >= 20) {
					age_stage = TextColour::Yellow;
				} else if (age_rating >= 10) {
					age_stage = TextColour::Gold;
				}

				this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_AGE,
						detailed ? STR_STATION_RATING_MAX_PERCENTAGE : STR_EMPTY,
						13,
						age_stage,
						ge->last_age,
						detailed ? STR_STATION_RATING_PERCENTAGE_COMMA : STR_EMPTY,
						RoundRating(age_rating));
				line_nr++;

				total_rating += age_rating;
			}
		}

		total_rating = Clamp(total_rating, 0, 255);

		if (detailed) {
			this->data[line_nr] = GetString(STR_STATION_RATING_TOOLTIP_TOTAL_RATING, ToPercent8(total_rating));
			line_nr++;
		}

		this->data[line_nr] = {};
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, Dimension &fill, Dimension &resize) override
	{
		if (widget != 0) return;

		size.height = WidgetDimensions::scaled.framerect.Vertical() + 2;

		for (uint i = 0; i <= RATING_TOOLTIP_MAX_LINES; i++) {
			if (this->data[i].empty()) break;

			uint width = GetStringBoundingBox(this->data[i]).width + WidgetDimensions::scaled.framerect.Horizontal() + 2;
			if (this->newgrf_rating_used && i >= 2 && i <= 4) {
				width += RATING_TOOLTIP_NEWGRF_INDENT;
			}
			size.width = std::max(size.width, width);
			size.height += GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal;
		}

		size.height -= WidgetDimensions::scaled.vsep_normal;
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		/* draw widget outlines */
		GfxFillRect(r.left, r.top, r.right, r.top + WidgetDimensions::scaled.bevel.top - 1, PC_BLACK);
		GfxFillRect(r.left, r.bottom - WidgetDimensions::scaled.bevel.bottom + 1, r.right, r.bottom, PC_BLACK);
		GfxFillRect(r.left, r.top, r.left + WidgetDimensions::scaled.bevel.left - 1,  r.bottom, PC_BLACK);
		GfxFillRect(r.right - WidgetDimensions::scaled.bevel.right + 1, r.top, r.right, r.bottom, PC_BLACK);

		int y = r.top + WidgetDimensions::scaled.framerect.top + 1;
		const int left0 = r.left + WidgetDimensions::scaled.framerect.left + 1;
		const int right0 = r.right - WidgetDimensions::scaled.framerect.right - 1;

		DrawString(left0, right0, y, this->data[0], TextColour::LightBlue, {AlignmentH::Centre, AlignmentV::Middle});

		y += GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal;

		for (uint i = 1; i <= RATING_TOOLTIP_MAX_LINES; i++) {
			if (this->data[i].empty()) break;

			int left = left0, right = right0;

			if (this->newgrf_rating_used && i >= 2 && i <= 4) {
				if (_current_text_dir == TD_RTL) {
					right -= RATING_TOOLTIP_NEWGRF_INDENT;
				} else {
					left += RATING_TOOLTIP_NEWGRF_INDENT;
				}
			}

			DrawString(left, right, y, this->data[i], TextColour::Black);

			y += GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.vsep_normal;
		}
	}

	void OnMouseLoop() override
	{
		if (!_cursor.in_window || !(_settings_client.gui.hover_delay_ms == 0 ? _right_button_down : _mouse_hovering)) {
			this->Close();
		}
	}
};

void GuiShowStationRatingTooltip(Window *parent, const Station *st, const CargoSpec *cs) {
	CloseWindowById(WindowClass::StationRatingTooltip, 0);
	new StationRatingTooltipWindow(parent, st, cs);
}

bool ShouldShowBaseStationViewportLabel(const BaseStation *bst)
{
	if (!_display_opt.Test(Station::IsExpected(bst) ? DisplayOption::ShowStationNames : DisplayOption::ShowWaypointNames)) return false;
	if (_display_opt.Test(DisplayOption::ShowCompetitorSigns) && (_local_company != bst->owner && bst->owner != OWNER_NONE)) return false;
	if (Waypoint::IsExpected(bst) && HasBit(Waypoint::From(bst)->waypoint_flags, WPF_HIDE_LABEL) && _settings_client.gui.allow_hiding_waypoint_labels &&
			!HasBit(_extra_display_opt, XDO_SHOW_HIDDEN_SIGNS)) return false;
	return true;
}

/** R3R: layout of the station yard (站场) management window. */
static constexpr NWidgetPart _nested_station_yard_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_SY_CAPTION), SetStringTip(STR_R3R_YARD_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_SY_LIST), SetMinimalSize(260, 130), SetResize(1, 10), SetToolTip(STR_R3R_YARD_LIST_TOOLTIP), SetScrollbar(WID_SY_SCROLLBAR), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_SY_SCROLLBAR),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_SY_YARD_SEL), SetMinimalSize(90, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_YARD_NAME_NONE, STR_R3R_YARD_SEL_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_ASSIGN), SetMinimalSize(60, 12), SetStringTip(STR_R3R_YARD_ASSIGN, STR_R3R_YARD_ASSIGN_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_NEW_YARD), SetMinimalSize(60, 12), SetStringTip(STR_R3R_YARD_NEW, STR_R3R_YARD_NEW_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_DISPATCH), SetMinimalSize(60, 12), SetStringTip(STR_R3R_DISPATCH_POOL_BUTTON, STR_R3R_DISPATCH_POOL_BUTTON_TOOLTIP),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_SY_SHARED_SEL), SetMinimalSize(80, 12), SetStringTip(STR_R3R_YARD_SHARED, STR_R3R_YARD_SHARED_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_WORKSHOP), SetMinimalSize(80, 12), SetStringTip(STR_R3R_YARD_WORKSHOP_NONE, STR_R3R_YARD_WORKSHOP_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_LOCATE), SetMinimalSize(50, 12), SetStringTip(STR_R3R_YARD_LOCATE, STR_R3R_YARD_LOCATE_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_RENAME), SetMinimalSize(60, 12), SetStringTip(STR_R3R_YARD_RENAME, STR_R3R_YARD_RENAME_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SY_DELETE), SetMinimalSize(60, 12), SetStringTip(STR_R3R_YARD_DELETE, STR_R3R_YARD_DELETE_TOOLTIP),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

static WindowDesc _station_yard_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "r3r_station_yard", 380, 200,
	WindowClass::StationYard, WindowClass::None,
	{}, _nested_station_yard_widgets
);

/** R3R (第 416 轮): open the dispatch pool (调度池) window of \a yard of \a station. */
void ShowStationDispatchWindow(StationID station, uint16_t yard);

/**
 * R3R: window which assigns the rail platforms of one station to any of its
 * yards (站场), creates new yards and picks each yard's shared fallback yard.
 *
 * The list shows one row per platform; a whole platform is always assigned
 * together (the command resolves the platform from the clicked tile).
 */
struct StationYardWindow : Window {
private:
	Scrollbar *scroll = nullptr;      ///< Scrollbar of the platform list.
	StationID station_id;             ///< The station whose yards are managed.
	std::vector<TileIndex> platforms; ///< North end of each platform.
	std::vector<uint16_t> platform_yards; ///< Yard of each entry of #platforms.
	int selected = -1;                ///< Selected index into #platforms, or -1.
	uint16_t sel_yard = Station::R3R_YARD_NONE; ///< Yard the toolbar buttons apply to (0 = no yard / whole station).
	uint16_t query_yard = Station::R3R_YARD_NONE; ///< Yard the pending rename query applies to (the selection may change while the query window is open).
	uint16_t pending_delete_yard = Station::R3R_YARD_NONE; ///< Yard the pending delete confirmation applies to.

	/** Rebuild the platform list from the station, keeping the selection if possible. */
	void RebuildPlatforms()
	{
		const TileIndex old = this->GetSelectedTile();

		this->platforms.clear();
		this->platform_yards.clear();

		const Station *st = Station::GetIfValid(this->station_id);
		if (st != nullptr) {
			R3REnumeratePlatforms(st, this->platforms);
			this->platform_yards.reserve(this->platforms.size());
			for (TileIndex t : this->platforms) this->platform_yards.push_back(st->R3RGetYardOfTile(t));
		}
		this->scroll->SetCount(this->platforms.size());

		this->selected = -1;
		if (old != INVALID_TILE) {
			auto it = std::find(this->platforms.begin(), this->platforms.end(), old);
			if (it != this->platforms.end()) this->selected = static_cast<int>(std::distance(this->platforms.begin(), it));
		}
		if (this->selected < 0 && !this->platforms.empty()) this->selected = 0;
		if (this->selected >= 0) this->scroll->ScrollTowards(this->selected);
	}

	/** The north-end tile of the selected platform, or INVALID_TILE. */
	TileIndex GetSelectedTile() const
	{
		if (this->selected < 0 || this->selected >= static_cast<int>(this->platforms.size())) return INVALID_TILE;
		return this->platforms[this->selected];
	}

	/** Whether the local company may edit the yards of this station. */
	bool CanEdit() const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		return st != nullptr && Company::IsValidID(st->owner) && st->owner == _local_company;
	}

	/** The (translated) label of \a yard at the managed station: the player's own
	 *  name for it when it has one, otherwise the default "yard n", each with the
	 *  shared/workshop markers appended. */
	std::string YardLabel(uint16_t yard) const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (yard == Station::R3R_YARD_NONE || st == nullptr || yard > st->R3RNumYards()) return GetString(STR_R3R_YARD_NAME_NONE);
		const bool shared = st->R3RIsYardShared(yard);
		const bool workshop = st->R3RIsYardWorkshop(yard);
		const std::string &name = st->R3RGetYardName(yard);
		if (!name.empty()) {
			if (shared && workshop) return GetString(STR_R3R_YARD_NAME_CUSTOM_SHARED_WORKSHOP, name);
			if (workshop) return GetString(STR_R3R_YARD_NAME_CUSTOM_WORKSHOP, name);
			if (shared) return GetString(STR_R3R_YARD_NAME_CUSTOM_SHARED, name);
			return GetString(STR_R3R_YARD_NAME_CUSTOM, name);
		}
		if (workshop) {
			return shared ? GetString(STR_R3R_YARD_NAME_N_SHARED_WORKSHOP, yard) : GetString(STR_R3R_YARD_NAME_N_WORKSHOP, yard);
		}
		return shared ? GetString(STR_R3R_YARD_NAME_N_SHARED, yard) : GetString(STR_R3R_YARD_NAME_N, yard);
	}

	/** The bare name of \a yard: its custom name if it has one, else the default
	 *  "[Yard n]" label. Used where the shared/workshop markers would be noise
	 *  (the fallback dropdown and the delete confirmation). */
	std::string YardPlainLabel(uint16_t yard) const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (yard == Station::R3R_YARD_NONE || st == nullptr || yard > st->R3RNumYards()) return GetString(STR_R3R_YARD_NAME_NONE);
		const std::string &name = st->R3RGetYardName(yard);
		if (!name.empty()) return GetString(STR_R3R_YARD_NAME_CUSTOM, name);
		return GetString(STR_R3R_YARD_NAME_N, yard);
	}

	/** Assign the selected platform to \a yard (or clear it for #Station::R3R_YARD_NONE). */
	void SetYardOfSelected(uint16_t yard)
	{
		const TileIndex t = this->GetSelectedTile();
		if (t == INVALID_TILE || !this->CanEdit()) return;
		Command<Commands::SetR3RStationYard>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, t, yard);
		this->RebuildPlatforms();
		this->SetDirty();
	}

	/** Create a new yard and select it as the current edit target. */
	void NewYard()
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || !this->CanEdit() || st->R3RNumYards() >= Station::R3R_MAX_YARDS) return;
		this->sel_yard = static_cast<uint16_t>(st->R3RNumYards() + 1);
		Command<Commands::SetR3RStationYardShared>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, Station::R3R_YARD_NONE, Station::R3R_YARD_NONE);
		this->SetDirty();
	}

	/** The shared fallback yard of the currently selected yard. */
	uint16_t SelectedSharedYard() const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr) return Station::R3R_YARD_NONE;
		return st->R3RYardSharedWith(this->sel_yard);
	}

	/** Set the shared fallback yard of the currently selected yard (#Station::R3R_YARD_NONE = none). */
	void SetSharedYardOfSelected(uint16_t shared_with)
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || !this->CanEdit() || this->sel_yard == Station::R3R_YARD_NONE || this->sel_yard > st->R3RNumYards()) return;
		if (shared_with == this->sel_yard) return; // 不能回落给自己
		Command<Commands::SetR3RStationYardShared>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, this->sel_yard, shared_with);
		this->SetDirty();
	}

	/** R3R: whether the currently selected yard is a workshop (检修所).
	 *  第 420 轮 (KI-599): 「整站」也有自己的检修所（只管没划进任何场的站台）。 */
	bool SelectedYardIsWorkshop() const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || this->sel_yard > st->R3RNumYards()) return false;
		return st->R3RIsYardWorkshop(this->sel_yard);
	}

	/** R3R: toggle the workshop status of the currently selected yard
	 *  (升级收费 = 平台数 × 车库造价，降级免费)。 */
	void ToggleWorkshopOfSelected()
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || !this->CanEdit() || this->sel_yard > st->R3RNumYards()) return;
		const bool now = st->R3RIsYardWorkshop(this->sel_yard);
		Command<Commands::SetR3RStationYardWorkshop>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, this->sel_yard, !now);
		this->SetDirty();
	}

	/** R3R: the yard the toolbar buttons apply to, or #Station::R3R_YARD_NONE when
	 *  the current selection is "whole station"/stale. */
	uint16_t GetSelectedYard() const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || this->sel_yard == Station::R3R_YARD_NONE || this->sel_yard > st->R3RNumYards()) return Station::R3R_YARD_NONE;
		return this->sel_yard;
	}

	/** Confirmation callback for deleting the selected yard. */
	static void DeleteYardCallback(Window *w, bool confirmed);

	/** R3R: give the selected yard a name of its own (空名字 = 恢复默认「n 场」标签). */
	void RenameSelectedYard()
	{
		const Station *st = Station::GetIfValid(this->station_id);
		const uint16_t yard = this->GetSelectedYard();
		if (st == nullptr || yard == Station::R3R_YARD_NONE || !this->CanEdit()) return;
		/* 场号在查询窗口打开期间可能因删场而改变，所以记住这次改名针对哪个场。 */
		this->query_yard = yard;
		ShowQueryString(st->R3RGetYardName(yard), STR_R3R_YARD_QUERY_RENAME, MAX_LENGTH_STATION_NAME_CHARS, this, CS_ALPHANUMERAL, QueryStringFlag::LengthIsInChars);
	}

	/** R3R: ask for confirmation, then delete the selected yard. */
	void DeleteSelectedYard()
	{
		const uint16_t yard = this->GetSelectedYard();
		if (yard == Station::R3R_YARD_NONE || !this->CanEdit()) return;
		this->pending_delete_yard = yard;
		ShowQuery(GetEncodedString(STR_R3R_YARD_QUERY_DELETE_CAPTION), GetEncodedString(STR_R3R_YARD_QUERY_DELETE, this->YardPlainLabel(yard)), this, DeleteYardCallback);
	}

public:
	StationYardWindow(WindowDesc &desc, StationID station) : Window(desc), station_id(station)
	{
		this->CreateNestedTree();
		this->scroll = this->GetScrollbar(WID_SY_SCROLLBAR);
		this->FinishInitNested(station);
	}

	void OnInit() override
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st != nullptr) this->owner = st->owner;
		this->RebuildPlatforms();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, Dimension &fill, Dimension &resize) override
	{
		if (widget == WID_SY_LIST) {
			resize.height = GetCharacterHeight(FontSize::Normal) + 2;
			size.height = resize.height * 8 + WidgetDimensions::scaled.framerect.Vertical();
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_SY_LIST) return;

		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		if (this->platforms.empty()) {
			DrawString(ir.left, ir.right, ir.top, STR_R3R_YARD_EMPTY);
			return;
		}

		/* R3R (2026-09-23): the row step must come from the LIST widget itself.
		 * Window::resize.step_height is the root container's resize_y, and
		 * NWidgetHorizontal computes that as lcm() over its children -- a child
		 * with a resize step of 0 (here the scrollbar, and in the bottom row the
		 * dropdown) zeroes the whole container. It was therefore 0, every platform
		 * row was drawn on the same line and the list looked like it had a single
		 * platform (玩家报告「只能看到一条站台」). Scrollbar::SetCapacityFromWidget()
		 * already uses the widget's own resize_y, so this keeps drawing and
		 * capacity consistent. */
		const NWidgetBase *list_widget = this->GetWidget<NWidgetBase>(WID_SY_LIST);
		const int step = (list_widget != nullptr && list_widget->resize_y > 0) ? static_cast<int>(list_widget->resize_y) : (GetCharacterHeight(FontSize::Normal) + 2);

		int y = ir.top;
		for (int i = this->scroll->GetPosition(); i < static_cast<int>(this->platforms.size()) && this->scroll->IsVisible(i); i++, y += step) {
			if (i == this->selected) GfxFillRect(r.left + 1, y, r.right, y + step - 1, PC_DARK_GREY);
			const TileIndex t = this->platforms[i];
			std::string text = GetString(STR_R3R_YARD_LIST_ITEM, i + 1, TileX(t), TileY(t));
			text += ' ';
			text += this->YardLabel(this->platform_yards[i]);
			DrawString(ir.left, ir.right, y, text);
		}
	}

	void OnResize() override
	{
		this->scroll->SetCapacityFromWidget(this, WID_SY_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	/** R3R: label of the shared fallback dropdown button ("共享: …"). */
	std::string SharedYardLabel() const
	{
		const uint16_t fb = this->SelectedSharedYard();
		if (fb == Station::R3R_YARD_NONE) return GetString(STR_R3R_YARD_SHARED_NONE);
		return this->YardPlainLabel(fb);
	}

	/** R3R: show the label of the currently selected yard on the dropdown button. */
	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_SY_YARD_SEL) return this->YardLabel(this->sel_yard);
		if (widget == WID_SY_SHARED_SEL) return GetString(STR_R3R_YARD_SHARED_SEL, this->SharedYardLabel());
		if (widget == WID_SY_WORKSHOP) {
			return GetString(this->SelectedYardIsWorkshop() ? STR_R3R_YARD_WORKSHOP_SET : STR_R3R_YARD_WORKSHOP_NONE);
		}
		/* R3R (KI-262): the caption contains a {STATION} parameter, so it has to be
		 * filled in here. The default implementation renders the string without any
		 * parameters at all, which showed "(invalid parameter)" in the title bar. */
		if (widget == WID_SY_CAPTION) return GetString(STR_R3R_YARD_CAPTION, this->station_id);
		return this->Window::GetWidgetString(widget, stringid);
	}

	void OnPaint() override
	{
		const bool can_edit = this->CanEdit();
		const bool has_sel = this->GetSelectedTile() != INVALID_TILE;
		const Station *st = Station::GetIfValid(this->station_id);
		const uint16_t num_yards = (st != nullptr) ? st->R3RNumYards() : 0;
		const bool sel_yard_valid = this->sel_yard != Station::R3R_YARD_NONE && this->sel_yard <= num_yards;
		/* 第 420 轮 (KI-599): 「整站」（场 ID 0）现在也有自己的检修所与调度池，
		 * 所以这两个按钮对整站同样可用，只有越界的残留 selection 才拦。 */
		const bool sel_ok = this->sel_yard <= num_yards;

		this->SetWidgetDisabledState(WID_SY_YARD_SEL, !can_edit);
		this->SetWidgetDisabledState(WID_SY_ASSIGN, !can_edit || !has_sel);
		this->SetWidgetDisabledState(WID_SY_NEW_YARD, !can_edit || num_yards >= Station::R3R_MAX_YARDS);
		/* 检修所不参与「停满回落」共享，因此选中检修所时共享下拉不可用。 */
		this->SetWidgetDisabledState(WID_SY_SHARED_SEL, !can_edit || !sel_yard_valid || this->SelectedYardIsWorkshop());
		this->SetWidgetDisabledState(WID_SY_WORKSHOP, !can_edit || !sel_ok);
		this->SetWidgetDisabledState(WID_SY_LOCATE, !has_sel);
		this->SetWidgetDisabledState(WID_SY_RENAME, !can_edit || !sel_yard_valid);
		this->SetWidgetDisabledState(WID_SY_DELETE, !can_edit || !sel_yard_valid);
		/* 调度池：整站选中时打开的是整站池，具体场选中时是该场的池。 */
		this->SetWidgetDisabledState(WID_SY_DISPATCH, !sel_ok);
		this->DrawWidgets();
	}

	void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!gui_scope) return;
		this->RebuildPlatforms();
		/* R3R: 删场会让其后各场的 ID 前移一位，选中的场号可能已经越界，
		 * 这时退回「整站」而不是继续指向一个不存在的场。 */
		const Station *st = Station::GetIfValid(this->station_id);
		const uint16_t num_yards = (st != nullptr) ? st->R3RNumYards() : 0;
		if (this->sel_yard > num_yards) this->sel_yard = Station::R3R_YARD_NONE;
		this->SetDirty();
	}

	void OnClick(Point pt, WidgetID widget, int click_count) override
	{
		switch (widget) {
			case WID_SY_LIST: {
				const int sel = this->scroll->GetScrolledRowFromWidget(pt.y, this, WID_SY_LIST, WidgetDimensions::scaled.framerect.top);
				if (sel == INT_MAX || sel >= static_cast<int>(this->platforms.size())) break;
				if (sel != this->selected) {
					this->selected = sel;
					this->SetDirty();
				}
				break;
			}

			case WID_SY_YARD_SEL: {
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(GetString(STR_R3R_YARD_NAME_NONE), Station::R3R_YARD_NONE, false));
				const Station *st = Station::GetIfValid(this->station_id);
				if (st != nullptr) {
					for (uint16_t y = 1; y <= st->R3RNumYards(); y++) {
						list.push_back(MakeDropDownListStringItem(this->YardLabel(y), y, false));
					}
				}
				ShowDropDownList(this, std::move(list), this->sel_yard, WID_SY_YARD_SEL, 0, {});
				break;
			}

			case WID_SY_ASSIGN:
				this->SetYardOfSelected(this->sel_yard);
				break;

			case WID_SY_NEW_YARD:
				this->NewYard();
				break;

			case WID_SY_SHARED_SEL: {
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(GetString(STR_R3R_YARD_SHARED_NONE), Station::R3R_YARD_NONE, false));
				const Station *st = Station::GetIfValid(this->station_id);
				if (st != nullptr) {
					/* 回流目标不能是自己，因此列表里跳过当前选中的场。 */
					for (uint16_t y = 1; y <= st->R3RNumYards(); y++) {
						if (y == this->sel_yard) continue;
						list.push_back(MakeDropDownListStringItem(this->YardPlainLabel(y), y, false));
					}
				}
				ShowDropDownList(this, std::move(list), this->SelectedSharedYard(), WID_SY_SHARED_SEL, 0, {});
				break;
			}

			case WID_SY_LOCATE: {
				const TileIndex t = this->GetSelectedTile();
				if (t != INVALID_TILE) ScrollMainWindowToTile(t);
				break;
			}

			case WID_SY_WORKSHOP:
				this->ToggleWorkshopOfSelected();
				break;

			case WID_SY_RENAME:
				this->RenameSelectedYard();
				break;

			case WID_SY_DELETE:
				this->DeleteSelectedYard();
				break;

			case WID_SY_DISPATCH:
				ShowStationDispatchWindow(this->station_id, this->GetSelectedYard());
				break;

			default:
				break;
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		if (widget == WID_SY_YARD_SEL && index >= 0 && index <= Station::R3R_MAX_YARDS) {
			this->sel_yard = static_cast<uint16_t>(index);
			this->SetDirty();
		} else if (widget == WID_SY_SHARED_SEL && index >= 0 && index <= Station::R3R_MAX_YARDS) {
			this->SetSharedYardOfSelected(static_cast<uint16_t>(index));
		}
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value()) return;
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || !this->CanEdit() || this->query_yard == Station::R3R_YARD_NONE || this->query_yard > st->R3RNumYards()) return;
		/* 空名字是被允许的：它表示恢复默认的「n 场」标签。 */
		Command<Commands::SetR3RStationYardName>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, this->query_yard, *str);
		this->SetDirty();
	}
};

void StationYardWindow::DeleteYardCallback(Window *w, bool confirmed)
{
	if (!confirmed) return;
	StationYardWindow *sy = static_cast<StationYardWindow *>(w);
	const uint16_t yard = sy->pending_delete_yard;
	if (yard == Station::R3R_YARD_NONE) return;
	Command<Commands::RemoveR3RStationYard>::Post(STR_ERROR_CAN_T_DO_THIS, sy->station_id, yard);
}

/** R3R: open (or bring to the front) the yard management window of \a station. */
void ShowStationYardWindow(StationID station)
{
	if (BringWindowToFrontById(WindowClass::StationYard, station) != nullptr) return;
	new StationYardWindow(_station_yard_desc, station);
}

/** R3R (第 428 轮, KI-621): 池条目指向的排程。
 *  条目按排程登记；旧档条目没记排程时回退到模板车名下的表，行为与旧版一致。 */
static const OrderList *R3RDispatchEntryScheduleGui(const Station::R3RStationYard::R3RDispatchPoolEntry &e)
{
	if (e.schedule != Station::R3R_DISPATCH_NO_SCHEDULE) {
		const OrderList *const ol = OrderList::GetIfValid(OrderListID(e.schedule));
		if (ol != nullptr) return ol;
	}
	const Vehicle *const v = Vehicle::GetIfValid(e.host);
	return (v != nullptr) ? v->orders : nullptr;
}

/** R3R (第 416 轮/第 417 轮): 一张排程能否当调度池的模板（表非空）。
 *  与 station_cmd.cpp 里的 R3RDispatchScheduleUsable 同义，只是这里用于筛选候选列表；
 *  真正的校验在命令层，所以两者不一致也只会让命令报错而不会写坏数据。
 *  R3R (第 417 轮): 按玩家拍板撤销「表里不能有解挂/挂接/等待挂接命令」的限制。 */
static bool R3RDispatchScheduleUsableGui(const OrderList *ol)
{
	return ol != nullptr && ol->GetNumOrders() > 0;
}

/** R3R (第 420 轮, KI-601 / 第 428 轮按排程): 调度池条目的显示名。
 *  优先排程名；无名时：有模板车就回退车名，无主排程则显示「未命名排程 #池下标」，
 *  因为无主排程没有车可回退，光写「未命名排程」会让多个条目无法区分。 */
static std::string R3RDispatchScheduleLabel(const OrderList *ol)
{
	if (ol == nullptr) return GetString(STR_R3R_DISPATCH_POOL_ENTRY_GONE);
	const std::string &name = ol->GetR3RScheduleName();
	if (!name.empty()) return name;
	const Vehicle *const first = ol->GetFirstSharedVehicle();
	if (first != nullptr) return GetString(STR_VEHICLE_NAME, first->index.base());
	return GetString(STR_R3R_SCHEDULE_UNNAMED) + " #" + std::to_string(ol->index.base());
}

/** R3R (第 420 轮, KI-601 / 第 428 轮按排程): 添加下拉的条目文案 =「调度名（车名）」。
 *  有名排程且与模板车名不同时把车名放进括号，帮玩家认出是哪一列；
 *  排程名本身为空时 R3RDispatchScheduleLabel 已经回退到车名，不再重复括号。 */
static std::string R3RDispatchPickerLabel(const OrderList *ol)
{
	const std::string schedule = R3RDispatchScheduleLabel(ol);
	const Vehicle *const first = ol->GetFirstSharedVehicle();
	if (first == nullptr || ol->GetR3RScheduleName().empty()) return schedule;
	const std::string vehicle = GetString(STR_VEHICLE_NAME, first->index.base());
	if (schedule == vehicle) return schedule;
	return schedule + " (" + vehicle + ")";
}

/** R3R (第 451 轮, KI-642): 规则变量的名字（下拉与行内标签共用）。 */
static StringID R3RDispatchRuleVarName(R3RDispatchRuleVariable var)
{
	switch (var) {
		case R3RDispatchRuleVariable::MaxSpeed: return STR_R3R_DISPATCH_RULE_VAR_SPEED;
		case R3RDispatchRuleVariable::Power: return STR_R3R_DISPATCH_RULE_VAR_POWER;
		case R3RDispatchRuleVariable::MaxTractiveEffort: return STR_R3R_DISPATCH_RULE_VAR_TE;
		case R3RDispatchRuleVariable::Reliability: return STR_R3R_DISPATCH_RULE_VAR_RELIABILITY;
		case R3RDispatchRuleVariable::None:
		default: return STR_R3R_DISPATCH_RULE_VAR_NONE;
	}
}

/** R3R (KI-642): 换变量时给的默认阈值（各量级一个能让玩家少按几次的起点）。 */
static int32_t R3RDispatchRuleDefault(R3RDispatchRuleVariable var)
{
	switch (var) {
		case R3RDispatchRuleVariable::MaxSpeed: return 100;
		case R3RDispatchRuleVariable::Power: return 1500;
		case R3RDispatchRuleVariable::MaxTractiveEffort: return 200;
		case R3RDispatchRuleVariable::Reliability: return 80;
		case R3RDispatchRuleVariable::None:
		default: return 0;
	}
}

/** R3R (KI-642): 点一次 +/- 的步长（速度 5、功率 100、牵引力 10、可靠性 1）。 */
static int32_t R3RDispatchRuleStep(R3RDispatchRuleVariable var)
{
	switch (var) {
		case R3RDispatchRuleVariable::MaxSpeed: return 5;
		case R3RDispatchRuleVariable::Power: return 100;
		case R3RDispatchRuleVariable::MaxTractiveEffort: return 10;
		case R3RDispatchRuleVariable::Reliability: return 1;
		case R3RDispatchRuleVariable::None:
		default: return 0;
	}
}

/**
 * R3R (第 451 轮, KI-642): 规则的可读文案，例如「最高速度 >= 160 km/h」。
 *
 * 数值单位交给游戏自己的格式符（{VELOCITY}/{POWER}/{FORCE}），因此与车库面板、
 * 车辆详情窗同源：玩家在面板上看到的数字就是这里该填的数字。
 */
static std::string R3RDispatchRuleText(const Station::R3RStationYard::R3RDispatchPoolEntry &e)
{
	if (e.rule_var == R3RDispatchRuleVariable::None) return GetString(STR_R3R_DISPATCH_RULE_VAR_NONE);
	const std::string op = GetString(e.rule_op == R3RDispatchRuleOp::AtMost ? STR_R3R_DISPATCH_RULE_OP_LE : STR_R3R_DISPATCH_RULE_OP_GE);
	const uint32_t value = static_cast<uint32_t>(std::max<int32_t>(0, e.rule_value));
	switch (e.rule_var) {
		case R3RDispatchRuleVariable::MaxSpeed:
			return GetString(STR_R3R_DISPATCH_RULE_TEXT_SPEED, op, PackVelocity(value, VehicleType::Train));
		case R3RDispatchRuleVariable::Power:
			return GetString(STR_R3R_DISPATCH_RULE_TEXT_POWER, op, value);
		case R3RDispatchRuleVariable::MaxTractiveEffort:
			/* 阈值按 kN 存（见 R3RDispatchClaimStats），{FORCE} 的入参是牛顿。 */
			return GetString(STR_R3R_DISPATCH_RULE_TEXT_TE, op, static_cast<int64_t>(value) * 1000);
		case R3RDispatchRuleVariable::Reliability:
			return GetString(STR_R3R_DISPATCH_RULE_TEXT_RELIABILITY, op, value);
		case R3RDispatchRuleVariable::None:
		default:
			return GetString(STR_R3R_DISPATCH_RULE_VAR_NONE);
	}
}

/** R3R (第 416 轮): layout of the dispatch pool (调度池) management window. */
static constexpr NWidgetPart _nested_station_dispatch_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_SD_CAPTION), SetStringTip(STR_R3R_DISPATCH_POOL_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_SD_LIST), SetMinimalSize(300, 130), SetResize(1, 10), SetToolTip(STR_R3R_DISPATCH_POOL_LIST_TOOLTIP), SetScrollbar(WID_SD_SCROLLBAR), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_SD_SCROLLBAR),
	EndContainer(),

	/* R3R (第 451 轮续): 规则不再逐条池条目编辑，改为一个按钮弹出独立的「分配规则程序」窗口。
	 * R3R (第 653 轮, 需求3): 同排再加「查看分配得该排程的段」（Q3-8 = B，只列本场领取的段）。 */
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SD_RULE), SetMinimalSize(120, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_DISPATCH_RULE_BTN, STR_R3R_DISPATCH_RULE_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SD_ASSIGNED_USERS), SetMinimalSize(130, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_DISPATCH_POOL_ASSIGNED_USERS, STR_R3R_DISPATCH_POOL_ASSIGNED_USERS_TOOLTIP),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_SD_YARD_SEL), SetMinimalSize(110, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_DISPATCH_POOL_YARD_NONE, STR_R3R_YARD_SEL_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SD_ADD), SetMinimalSize(50, 12), SetStringTip(STR_R3R_DISPATCH_POOL_ADD, STR_R3R_DISPATCH_POOL_ADD_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SD_DELETE), SetMinimalSize(50, 12), SetStringTip(STR_R3R_DISPATCH_POOL_DELETE, STR_R3R_DISPATCH_POOL_DELETE_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SD_SLOTS_DOWN), SetMinimalSize(20, 12), SetStringTip(STR_R3R_DISPATCH_POOL_SLOTS_DOWN, STR_R3R_DISPATCH_POOL_SLOTS_TOOLTIP),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_SD_SLOTS_UP), SetMinimalSize(20, 12), SetStringTip(STR_R3R_DISPATCH_POOL_SLOTS_UP, STR_R3R_DISPATCH_POOL_SLOTS_TOOLTIP),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

static WindowDesc _station_dispatch_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "r3r_station_dispatch", 340, 214,
	WindowClass::StationDispatch, WindowClass::None,
	{}, _nested_station_dispatch_widgets
);

/**
 * R3R (第 416 轮): 调度池（dispatch pool）管理窗口。
 *
 * 一行 = 本场池里的一条班次（模板车 + 命令数 + 已用/总坑位）。可添加（从全图
 * 列车里挑一辆作模板）、移除、加减坑位。所有修改都走命令层，因此多人/回放安全。
 */
struct StationDispatchWindow : Window {
private:
	Scrollbar *scroll = nullptr;   ///< Scrollbar of the pool list.
	StationID station_id;          ///< The station whose yard pools are managed.
	uint16_t yard = Station::R3R_YARD_NONE; ///< Yard whose pool is shown.
	std::vector<uint16_t> rows;    ///< Indices into the yard's pool which are currently usable.
	int selected = -1;             ///< Selected index into #rows, or -1.
	uint16_t pending_delete_index = 0; ///< Pool index the pending delete confirmation applies to.

	/** R3R (第 420 轮, KI-599): the pool of #yard; the whole-station pool (场 ID 0) is a
	 *  real entity now, so this returns nullptr only when the station/yard is invalid. */
	const std::vector<Station::R3RStationYard::R3RDispatchPoolEntry> *GetPool() const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st == nullptr || this->yard > st->R3RNumYards()) return nullptr;
		return st->R3RDispatchPoolRef(this->yard);
	}

	/** Rebuild #rows from the station, keeping the selected pool entry when possible. */
	void Rebuild(bool keep_selection = true)
	{
		const int prev_selected = this->selected;
		const uint16_t prev_pool_index = (keep_selection && prev_selected >= 0 && prev_selected < static_cast<int>(this->rows.size()))
				? this->rows[prev_selected] : static_cast<uint16_t>(UINT16_MAX);
		this->rows.clear();
		this->selected = -1;

		const Station *st = Station::GetIfValid(this->station_id);
		if (st != nullptr) {
			/* 只有越界的残留 selection 才回退；「整站」是合法选择，不再被强制改成 1 场。 */
			if (this->yard > st->R3RNumYards()) this->yard = Station::R3R_YARD_NONE;
			const std::vector<Station::R3RStationYard::R3RDispatchPoolEntry> *const pool = this->GetPool();
			if (pool != nullptr) {
				/* 第 428 轮 (KI-621): 条目身份是排程（不是模板车）。这里**不再**按可用性
				 * 过滤 —— 排程被释放后条目仍然存在（limit/issued 还占着），以前它从列表里
				 * 消失就再也删不掉。现在它会以「(已消失)」显示，玩家可以正常删除。 */
				for (size_t i = 0; i < pool->size(); i++) {
					this->rows.push_back(static_cast<uint16_t>(i));
				}
			}
		} else {
			this->yard = Station::R3R_YARD_NONE;
		}

		this->scroll->SetCount(this->rows.size());
		/* R3R (第 610 轮): 增减坑位/增删条目只改变池内容，行的身份是池下标，选中项必须保持；
		 * 旧实现每次 Rebuild 都把 selected 重置为 0（"选中 2，增加坑位之后跳回 1"）。
		 * 切换场时调用方传 keep_selection=false，仍从第一项开始。 */
		if (prev_pool_index != static_cast<uint16_t>(UINT16_MAX)) {
			for (size_t i = 0; i < this->rows.size(); i++) {
				if (this->rows[i] == prev_pool_index) {
					this->selected = static_cast<int>(i);
					break;
				}
			}
		}
		if (this->selected < 0 && !this->rows.empty()) this->selected = 0;
	}

	/** The selected pool entry, or nullptr. */
	const Station::R3RStationYard::R3RDispatchPoolEntry *GetSelectedEntry() const
	{
		const std::vector<Station::R3RStationYard::R3RDispatchPoolEntry> *const pool = this->GetPool();
		if (pool == nullptr) return nullptr;
		if (this->selected < 0 || this->selected >= static_cast<int>(this->rows.size())) return nullptr;
		const uint16_t idx = this->rows[this->selected];
		if (idx >= pool->size()) return nullptr;
		return &(*pool)[idx];
	}

	/** Whether the local company may edit this station's pools. */
	bool CanEdit() const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		return st != nullptr && Company::IsValidID(st->owner) && st->owner == _local_company;
	}

	/** Plain label of \a yard ("[n 场]" or the player's own name). */
	std::string YardLabel(uint16_t y) const
	{
		const Station *st = Station::GetIfValid(this->station_id);
		/* 第 420 轮 (KI-599): 「整站」是可选择的池，标签按整站显示。 */
		if (y == Station::R3R_YARD_NONE) return GetString(STR_R3R_YARD_NAME_NONE);
		if (st == nullptr || y > st->R3RNumYards()) return GetString(STR_R3R_DISPATCH_POOL_YARD_NONE);
		const std::string &name = st->R3RGetYardName(y);
		if (!name.empty()) return name;
		return GetString(STR_R3R_YARD_NAME_N, y);
	}

	/** Change the slots of the selected entry by \a delta. */
	void ChangeSlots(int delta)
	{
		const Station::R3RStationYard::R3RDispatchPoolEntry *e = this->GetSelectedEntry();
		if (e == nullptr || !this->CanEdit()) return;
		const int next = std::clamp<int>(static_cast<int>(e->limit) + delta, 1, 256);
		if (next == e->limit) return;
		Command<Commands::SetR3RDispatchPoolLimit>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, this->yard, this->rows[this->selected], static_cast<uint16_t>(next));
		this->SetDirty();
	}

	/** R3R (第 451 轮续): 打开本场（yard == 0 即整站）的「分配规则程序」编辑窗口。
	 *  规则现在是「一个站场一份程序」，与选中的池条目无关。 */
	void OpenRuleProgram()
	{
		if (!this->CanEdit()) return;
		ShowDispatchProgramWindow(this->station_id, this->yard);
	}

	/** Confirmation callback for removing the selected entry. */
	static void DeleteEntryCallback(Window *w, bool confirmed);

public:
	StationDispatchWindow(WindowDesc &desc, StationID station, uint16_t y) : Window(desc), station_id(station), yard(y)
	{
		this->CreateNestedTree();
		this->scroll = this->GetScrollbar(WID_SD_SCROLLBAR);
		this->FinishInitNested(station);
	}

	void OnInit() override
	{
		const Station *st = Station::GetIfValid(this->station_id);
		if (st != nullptr) this->owner = st->owner;
		this->Rebuild();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, Dimension &fill, Dimension &resize) override
	{
		if (widget == WID_SD_LIST) {
			resize.height = GetCharacterHeight(FontSize::Normal) + 2;
			size.height = resize.height * 8 + WidgetDimensions::scaled.framerect.Vertical();
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_SD_LIST) return;

		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		/* 第 420 轮 (KI-599): 整站池（场 ID 0）也是真实存在的池。 */
		const std::vector<Station::R3RStationYard::R3RDispatchPoolEntry> *const pool = this->GetPool();
		if (pool == nullptr) {
			DrawString(ir.left, ir.right, ir.top, STR_R3R_DISPATCH_POOL_YARD_NONE);
			return;
		}
		if (this->rows.empty()) {
			DrawString(ir.left, ir.right, ir.top, STR_R3R_DISPATCH_POOL_EMPTY);
			return;
		}

		/* 行距必须取自列表控件本身（KI-262 同族：容器的 resize_y 可能被
		 * 步长为 0 的兄弟控件（滚动条）拉成 0，导致所有行画在同一行）。 */
		const NWidgetBase *list_widget = this->GetWidget<NWidgetBase>(WID_SD_LIST);
		const int step = (list_widget != nullptr && list_widget->resize_y > 0) ? static_cast<int>(list_widget->resize_y) : (GetCharacterHeight(FontSize::Normal) + 2);

		int y = ir.top;
		for (int i = this->scroll->GetPosition(); i < static_cast<int>(this->rows.size()) && this->scroll->IsVisible(i); i++, y += step) {
			if (i == this->selected) GfxFillRect(r.left + 1, y, r.right, y + step - 1, PC_DARK_GREY);
			const uint16_t idx = this->rows[i];
			if (idx >= pool->size()) continue;
			const Station::R3RStationYard::R3RDispatchPoolEntry &e = (*pool)[idx];
			/* {RAW_STRING} 需要一个字符串参数，所以先取名字再拼。
			 * 第 420 轮 (KI-601): 优先显示排程名，空则回退模板车车名。
			 * 第 428 轮 (KI-621): 条目按排程登记，无主排程也有名字可显示。 */
			const OrderList *const entry_orders = R3RDispatchEntryScheduleGui(e);
			const int num_orders = (entry_orders != nullptr) ? static_cast<int>(entry_orders->GetNumOrders()) : 0;
			const std::string schedule_name = R3RDispatchScheduleLabel(entry_orders);
			/* 第 451 轮续: 分配规则改为「一个场一份程序」，条目行不再跟规则文本
			 * （程序是整场的，挂在条目行上会误导玩家以为是逐条生效的）。 */
			const std::string line = GetString(STR_R3R_DISPATCH_POOL_ENTRY, schedule_name, num_orders, e.issued, e.limit);
			DrawString(ir.left, ir.right, y, line);
		}
	}

	void OnResize() override
	{
		this->scroll->SetCapacityFromWidget(this, WID_SD_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_SD_YARD_SEL) return GetString(STR_R3R_DISPATCH_POOL_YARD_SEL, this->YardLabel(this->yard));
		if (widget == WID_SD_CAPTION) return GetString(STR_R3R_DISPATCH_POOL_CAPTION_STATION, this->station_id);
		return this->Window::GetWidgetString(widget, stringid);
	}

	void OnPaint() override
	{
		const bool can_edit = this->CanEdit();
		const bool has_entry = this->GetSelectedEntry() != nullptr;
		/* R3R (第 419 轮): choosing which yard to look at is a read-only operation, so the
		 * selector must never be disabled (KI-592: it could not be pressed at all). */
		/* 第 420 轮 (KI-599): 整站池也能加条目，所以不再按 yard == 0 禁用。 */
		this->SetWidgetDisabledState(WID_SD_ADD, !can_edit);
		this->SetWidgetDisabledState(WID_SD_DELETE, !can_edit || !has_entry);
		this->SetWidgetDisabledState(WID_SD_SLOTS_DOWN, !can_edit || !has_entry);
		this->SetWidgetDisabledState(WID_SD_SLOTS_UP, !can_edit || !has_entry);
		/* 第 451 轮续: 「规则」按钮打开整场（或整站）的规则程序，与有没有选中条目无关。 */
		this->SetWidgetDisabledState(WID_SD_RULE, !can_edit);
		/* R3R (第 653 轮, 需求3): 只读列表，选中条目且排程可用时可点。 */
		const Station::R3RStationYard::R3RDispatchPoolEntry *const sel_entry = this->GetSelectedEntry();
		this->SetWidgetDisabledState(WID_SD_ASSIGNED_USERS, sel_entry == nullptr || R3RDispatchEntryScheduleGui(*sel_entry) == nullptr);
		this->DrawWidgets();
	}

	void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!gui_scope) return;
		this->Rebuild();
		this->SetDirty();
	}

	void OnClick(Point pt, WidgetID widget, int click_count) override
	{
		switch (widget) {
			case WID_SD_LIST: {
				const int sel = this->scroll->GetScrolledRowFromWidget(pt.y, this, WID_SD_LIST, WidgetDimensions::scaled.framerect.top);
				if (sel == INT_MAX || sel >= static_cast<int>(this->rows.size())) break;
				if (sel != this->selected) {
					this->selected = sel;
					this->SetDirty();
				}
				break;
			}

			case WID_SD_YARD_SEL: {
				const Station *st = Station::GetIfValid(this->station_id);
				/* R3R (第 419 轮): an empty dropdown looks like a dead button, so tell the
				 * player why nothing happens (KI-592).
				 * 第 420 轮 (KI-599): 「整站」也是一项，因此一个场都没建时下拉不再是空的。 */
				if (st == nullptr) break;
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(this->YardLabel(Station::R3R_YARD_NONE), Station::R3R_YARD_NONE, false));
				for (uint16_t y = 1; y <= st->R3RNumYards(); y++) {
					list.push_back(MakeDropDownListStringItem(this->YardLabel(y), y, false));
				}
				ShowDropDownList(this, std::move(list), this->yard, WID_SD_YARD_SEL, 0, {});
				break;
			}

			case WID_SD_ADD: {
				const std::vector<Station::R3RStationYard::R3RDispatchPoolEntry> *const pool = this->GetPool();
				if (pool == nullptr) break;
				const Station *const st = Station::GetIfValid(this->station_id);
				if (st == nullptr) break;
				/* 第 428 轮 (KI-621): 候选改成「排程」而不是「模板车」——
				 *  · 多列车共享同一张表时只出现一次（条目按排程去重）；
				 *  · 无主排程（没有车、first_shared 为空）也能登记；
				 *  · 别家公司的私有表不列出来（命令层也会拒，列出来只会让玩家点了报错）。 */
				DropDownList list;
				for (const OrderList *ol : OrderList::Iterate()) {
					if (!R3RDispatchScheduleUsableGui(ol)) continue;
					if (ol->GetR3RScheduleOwner() != st->owner && !R3RScheduleAccessibleBy(ol, st->owner)) continue;
					const uint32_t schedule = ol->index.base();
					bool already = false;
					for (const auto &e : *pool) {
						const OrderList *const entry_orders = R3RDispatchEntryScheduleGui(e);
						if (entry_orders == ol || (entry_orders != nullptr && entry_orders->index.base() == schedule)) {
							already = true;
							break;
						}
					}
					if (already) continue;
					/* 第 420 轮 (KI-601): 下拉里显示「调度名（车名）」，让玩家既认得出调度也认得出车。 */
					std::string text = R3RDispatchPickerLabel(ol);
					list.push_back(MakeDropDownListStringItem(std::move(text), static_cast<int>(schedule), false));
				}
				if (list.empty()) {
					ShowErrorMessage(GetEncodedString(STR_R3R_DISPATCH_POOL_ADD_EMPTY), GetEncodedString(STR_R3R_DISPATCH_POOL_ADD_EMPTY), WarningLevel::Warning);
					break;
				}
				ShowDropDownList(this, std::move(list), -1, WID_SD_ADD, 0, {});
				break;
			}

			case WID_SD_DELETE: {
				const Station::R3RStationYard::R3RDispatchPoolEntry *e = this->GetSelectedEntry();
				if (e == nullptr || !this->CanEdit()) break;
				this->pending_delete_index = this->rows[this->selected];
				/* 第 420 轮 (KI-601): 删除确认同样按调度名显示，与列表行一致。 */
				const std::string label = R3RDispatchScheduleLabel(R3RDispatchEntryScheduleGui(*e));
				ShowQuery(GetEncodedString(STR_R3R_DISPATCH_POOL_DELETE), GetEncodedString(STR_R3R_DISPATCH_POOL_DELETE_CONFIRM, label), this, DeleteEntryCallback);
				break;
			}

			case WID_SD_SLOTS_DOWN:
				this->ChangeSlots(-1);
				break;

			case WID_SD_SLOTS_UP:
				this->ChangeSlots(+1);
				break;

			case WID_SD_RULE:
				this->OpenRuleProgram();
				break;

			case WID_SD_ASSIGNED_USERS: {
				const Station::R3RStationYard::R3RDispatchPoolEntry *const e = this->GetSelectedEntry();
				if (e == nullptr) break;
				const OrderList *const ol = R3RDispatchEntryScheduleGui(*e);
				if (ol == nullptr) break;
				/* R3R (第 653 轮, 需求3 + Q3-8 B): 只列从本场领取该排程的段。 */
				ShowR3RScheduleUsersWindow(ol->index, R3RScheduleUsersMode::Assigned, this->station_id, this->yard);
				break;
			}

			default:
				break;
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		if (widget == WID_SD_YARD_SEL && index >= 0 && index <= Station::R3R_MAX_YARDS) {
			this->yard = static_cast<uint16_t>(index);
			this->Rebuild(false);
			this->SetDirty();
		} else if (widget == WID_SD_ADD && index >= 0 && this->yard <= Station::R3R_MAX_YARDS) {
			Command<Commands::AddR3RDispatchPoolEntry>::Post(STR_ERROR_CAN_T_DO_THIS, this->station_id, this->yard,
					static_cast<uint32_t>(index), static_cast<uint16_t>(1));
			this->SetDirty();
		}
	}
};

void StationDispatchWindow::DeleteEntryCallback(Window *w, bool confirmed)
{
	if (!confirmed) return;
	StationDispatchWindow *sd = static_cast<StationDispatchWindow *>(w);
	Command<Commands::RemoveR3RDispatchPoolEntry>::Post(STR_ERROR_CAN_T_DO_THIS, sd->station_id, sd->yard, sd->pending_delete_index);
}

/** R3R (第 416 轮): open (or bring to the front) the dispatch pool window of \a yard. */
void ShowStationDispatchWindow(StationID station, uint16_t yard)
{
	if (BringWindowToFrontById(WindowClass::StationDispatch, station) != nullptr) return;
	new StationDispatchWindow(_station_dispatch_desc, station, yard);
}

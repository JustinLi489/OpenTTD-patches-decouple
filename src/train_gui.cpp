/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file train_gui.cpp GUI for trains. */

#include "stdafx.h"
#include "window_gui.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "train.h"
#include "train_cmd.h"
#include "strings_func.h"
#include "vehicle_func.h"
#include "vehicle_gui_base.h"
#include "zoom_func.h"
#include "settings_type.h"
#include "core/backup_type.hpp"
#include "couple_group.h"
#include "r3r_schedule_gui.h"
#include <unordered_set> // R3R (第 629 轮, KI-862): expanded cargo-flow wagons.

#include "table/strings.h"

#include "safeguards.h"

uint16_t GetTrainVehicleMaxSpeed(const Train *u, const RailVehicleInfo &rvi_u, const Train *front);

/**
 * Callback for building wagons.
 */
void CcBuildWagon(const CommandCost &result, TileIndex tile)
{
	if (result.Failed()) return;

	auto veh_id = result.GetResultData<VehicleID>();
	if (!veh_id.has_value()) return;

	/* find a locomotive in the depot. */
	const Vehicle *found = nullptr;
	for (const Train *t = Train::From(GetFirstVehicleOnTile(tile, VehicleType::Train)); t != nullptr; t = t->HashTileNext()) {
		if (t->IsFrontEngine() && t->IsStoppedInDepot()) {
			if (found != nullptr) return; // must be exactly one.
			found = t;
		}
	}

	/* if we found a loco, */
	if (found != nullptr) {
		found = found->Last();
		/* put the new wagon at the end of the loco. */
		Command<Commands::MoveRailVehicle>::Post(found->tile, *veh_id, found->index, MoveRailVehicleFlags::None);
		InvalidateVehicleListWindows(VehicleType::Train);
	}
}

/**
 * R3R: Find the last vehicle of the coupled-on segment whose first vehicle is \a seg.
 * Normally that is the vehicle carrying the segment-back marker; a segment without
 * such a marker (e.g. from an older save) falls back to the next segment front or the
 * end of the chain, matching how the depot cuts segments out of their chain.
 * @param seg First vehicle of the segment.
 * @return The last vehicle of the segment.
 */
static const Train *GetSegmentTail(const Train *seg)
{
	const Train *tail = seg;
	while (!tail->IsSegmentBack() && tail->Next() != nullptr && !tail->Next()->IsSegmentFront()) tail = tail->Next();
	return tail;
}

/**
 * R3R (round 646): does the physical chain contain vehicles of more than one owner?
 * A chain coupled across a company boundary keeps the original owner on every car,
 * so the details/view window marks each car with its owner's colour in that case.
 */
static bool R3RChainHasMultipleOwners(const Train *v)
{
	if (v == nullptr) return false;
	const Train *const head = Train::From(v->First());
	const Owner first_owner = head->owner;
	for (const Train *u = head; u != nullptr; u = u->Next()) {
		if (u->owner != first_owner) return true;
	}
	return false;
}

/**
 * R3R (round 646): draw a small company-coloured frame in front of one car.
 * @param owner  Owner company of the car.
 * @param left   Left edge of the frame in the caller's draw coordinates.
 * @param top    Top edge of the frame in the caller's draw coordinates.
 * @param width  Width of the frame.
 * @param height Height of the frame.
 */
static void R3RDrawCompanyOwnerFrame(Owner owner, int left, int top, int width, int height)
{
	if (width <= 0 || height <= 0 || !Company::IsValidID(owner)) return;
	const Rect r = {left, top, left + width - 1, top + height - 1};
	GfxFillRect(r, GetColourGradient(_company_colours[owner], Shade::Normal));
	DrawFrameRect(r.Expand(1), Colours::White, FrameFlag::BorderOnly);
}

/**
 * Highlight the position where a rail vehicle is dragged over by drawing a light gray background.
 * @param px        The current x position to draw from.
 * @param max_width The maximum space available to draw.
 * @param y         The vertical centre position to draw from.
 * @param selection Selected vehicle that is dragged. When it is the front of a
 *                  coupled-on segment, the whole segment is the dragged unit.
 * @param chain     Whether a whole chain is dragged.
 * @return The width of the highlight mark.
 */
static int HighlightDragPosition(int px, int max_width, int y, VehicleID selection, bool chain)
{
	bool rtl = _current_text_dir == TD_RTL;

	assert(selection != VehicleID::Invalid());
	/* R3R: a coupled-on segment is dragged as a whole, so the preview covers the
	 * whole segment instead of everything behind the grabbed vehicle. */
	const Train *sel_head = Train::Get(selection);
	const Train *sel_tail = (chain && sel_head->IsSegmentFront()) ? GetSegmentTail(sel_head) : nullptr;
	int dragged_width = 0;
	for (Train *t = Train::Get(selection); t != nullptr; t = chain ? t->Next() : (t->HasArticulatedPart() ? t->GetNextArticulatedPart() : nullptr)) {
		dragged_width += t->GetDisplayImageWidth(nullptr);
		if (t == sel_tail) break;
	}

	int drag_hlight_left = rtl ? std::max(px - dragged_width + 1, 0) : px;
	int drag_hlight_right = rtl ? px : std::min(px + dragged_width, max_width) - 1;
	int drag_hlight_width = std::max(drag_hlight_right - drag_hlight_left + 1, 0);

	if (drag_hlight_width > 0) {
		int height = ScaleSpriteTrad(12);
		int top = y - height / 2;
		Rect r = {drag_hlight_left, top, drag_hlight_right, top + height - 1};
		/* Sprite-scaling is used here as the area is from sprite size */
		GfxFillRect(r.Shrink(ScaleSpriteTrad(1)), GetColourGradient(Colours::Grey, Shade::Lightest));
	}

	return drag_hlight_width;
}

/**
 * Draws an image of a whole train
 * @param v         Front vehicle
 * @param r         Rect to draw at
 * @param selection Selected vehicle to draw a frame around
 * @param image_type Context where the image is being drawn.
 * @param skip      Number of pixels to skip at the front (for scrolling)
 * @param drag_dest The vehicle another one is dragged over, \c VehicleID::Invalid() if none.
 */
void DrawTrainImage(const Train *v, const Rect &r, VehicleID selection, EngineImageType image_type, int skip, VehicleID drag_dest)
{
	bool rtl = _current_text_dir == TD_RTL;
	Direction dir = rtl ? Direction::E : Direction::W;

	DrawPixelInfo tmp_dpi;
	/* Position of highlight box */
	int highlight_l = 0;
	int highlight_r = 0;
	int max_width = r.Width();

	/* R3R (KI-135): a degenerate (zero or negative sized) rect trips the
	 * assertion inside FillDrawPixelInfo() before it can return false. Nothing
	 * can be visible in such a rect, so bail out; see DrawRoadVehImage() for the
	 * reasoning and for the probe-line cap. */
	if (max_width <= 0 || r.Height() <= 0) {
		static int r3r_degenerate_logged = 0;
		if (r3r_degenerate_logged < 16) {
			r3r_degenerate_logged++;
		}
		return;
	}

	if (!FillDrawPixelInfo(&tmp_dpi, r)) return;

	{
		AutoRestoreBackup dpi_backup(_cur_dpi, &tmp_dpi);

		bool do_overlays = ShowCargoIconOverlay();
		/* List of overlays, only used if cargo icon overlays are enabled. */
		static std::vector<CargoIconOverlay> overlays;

		int px = rtl ? max_width + skip : -skip;
		int y = r.Height() / 2;
		bool sel_articulated = false;
		bool dragging = (drag_dest != VehicleID::Invalid());
		bool drag_at_end_of_train = (drag_dest == v->index); // Head index is used to mark dragging at end of train.
		/* R3R: when a coupled-on segment is dragged, the frame covers the whole
		 * segment, i.e. it stops at the segment tail instead of the train end. */
		const Train *sel_head = (selection != VehicleID::Invalid()) ? Train::Get(selection) : nullptr;
		const Train *sel_tail = (sel_head != nullptr && _cursor.vehchain && sel_head->IsSegmentFront()) ? GetSegmentTail(sel_head) : nullptr;
		bool sel_frame_done = false;
		for (; v != nullptr && (rtl ? px > 0 : px < max_width); v = v->Next()) {
			if (dragging && !drag_at_end_of_train && drag_dest == v->index) {
				/* Highlight the drag-and-drop destination inside the train. */
				int drag_hlight_width = HighlightDragPosition(px, max_width, y, selection, _cursor.vehchain);
				px += rtl ? -drag_hlight_width : drag_hlight_width;
			}

			Point offset;
			int width = Train::From(v)->GetDisplayImageWidth(&offset);

			if (rtl ? px + width > 0 : px - width < max_width) {
				PaletteID pal = v->vehstatus.Test(VehState::Crashed) ? PALETTE_CRASH : GetVehiclePalette(v);
				VehicleSpriteSeq seq;
				v->GetImage(dir, image_type, &seq);
				seq.Draw(px + (rtl ? -offset.x : offset.x), y + offset.y, pal, v->vehstatus.Test(VehState::Crashed));
			}

			if (!v->IsArticGroupMember()) sel_articulated = false;

			if (v->index == selection) {
				/* Set the highlight position */
				highlight_l = rtl ? px - width : px;
				highlight_r = rtl ? px - 1 : px + width - 1;
				sel_articulated = true;
			} else if (!sel_frame_done && ((_cursor.vehchain && highlight_r != 0) || sel_articulated)) {
				if (rtl) {
					highlight_l -= width;
				} else {
					highlight_r += width;
				}
				if (v == sel_tail) sel_frame_done = true;
			}

			if (do_overlays) AddCargoIconOverlay(overlays, px, width, v);
			px += rtl ? -width : width;
		}

		if (do_overlays) {
			DrawCargoIconOverlays(overlays, y);
			overlays.clear();
		}

		if (dragging && drag_at_end_of_train) {
			/* Highlight the drag-and-drop destination at the end of the train. */
			HighlightDragPosition(px, max_width, y, selection, _cursor.vehchain);
		}
	}

	if (highlight_l != highlight_r) {
		/* Draw the highlight. Now done after drawing all the engines, as
		 * the next engine after the highlight could overlap it. */
		int height = ScaleSpriteTrad(12);
		Rect hr = {highlight_l, 0, highlight_r, height - 1};
		DrawFrameRect(hr.Translate(r.left, CentreBounds(r.top, r.bottom, height)).Expand(WidgetDimensions::scaled.bevel), Colours::White, FrameFlag::BorderOnly);
	}
}

/** Helper struct for the cargo details information */
struct CargoSummaryFlow {
	StationID source;      ///< Station the cargo was loaded at.
	StationID destination; ///< R3R: final destination of the cargo, Invalid when unknown.
	uint amount;           ///< Amount carried on this flow.
};

/** Helper struct for the cargo details information */
struct CargoSummaryItem {
	CargoType cargo;  ///< The cargo that is carried
	StringID subtype; ///< STR_EMPTY if none
	uint capacity;    ///< Amount that can be carried
	uint amount;      ///< Amount that is carried
	StationID source; ///< One of the source stations
	std::vector<CargoSummaryFlow> flows; ///< R3R (第 620 轮): per source -> destination breakdown of the cargo carried.

	/**
	 * Used by std::find() and similar functions.
	 * @param other The other item.
	 * @return \c true iff both items have the same cargo.
	 */
	inline bool operator == (const CargoSummaryItem &other) const
	{
		return !(this->cargo != other.cargo);
	}
};

static const uint TRAIN_DETAILS_MIN_INDENT  = 32; ///< Minimum indent level in the train details window
static const uint TRAIN_DETAILS_MAX_INDENT  = 72; ///< Maximum indent level in the train details window; wider than this and we start on a new line

/** Container for the cargo summary information. */
typedef std::vector<CargoSummaryItem> CargoSummary;
/** Reused container of cargo details */
static CargoSummary _cargo_summary;

/* R3R (第 629 轮, KI-862): which wagons have their cargo origin-destination flows
 * expanded. Keyed by the base vehicle index of the articulated group (the `v`
 * of the draw loop, whose id is stable while the window is open). Default is
 * collapsed: one line showing only how much cargo this wagon carries. */
static std::unordered_set<uint32_t> _r3r_expanded_cargo_wagons;

static bool R3RIsCargoFlowExpanded(const Vehicle *v)
{
	return v != nullptr && _r3r_expanded_cargo_wagons.find(v->index.base()) != _r3r_expanded_cargo_wagons.end();
}

/**
 * Draw the details cargo tab for the given vehicle at the given position
 *
 * @param item  Data to draw
 * @param left  The left most coordinate to draw
 * @param right The right most coordinate to draw
 * @param y     The y coordinate
 */
static void TrainDetailsCargoTab(const CargoSummaryItem *item, int left, int right, int y)
{
	std::string str;
	if (!IsValidCargoType(item->cargo)) {
		str = GetString(STR_QUANTITY_N_A);
	} else if (item->amount == 0) {
		str = GetString(STR_VEHICLE_DETAILS_CARGO_EMPTY);
	} else if (FreightWagonMult(item->cargo) > 1) {
		/* R3R (第 629 轮, KI-862): 收起状态只显示“这节车厢装了多少”，来源与目的地
		 * 展开后按货包逐条显示。 */
		str = GetString(STR_VEHICLE_DETAILS_CARGO_AMOUNT_MULT, item->cargo, item->amount, _settings_game.vehicle.freight_trains);
	} else {
		str = GetString(STR_VEHICLE_DETAILS_CARGO_AMOUNT, item->cargo, item->amount);
	}
	DrawString(left, right, y, str, TextColour::LightBlue);
}

/**
 * R3R (KI-640, 第 447 轮): can {ENGINE} be rendered for this prototype at all?
 *
 * Mirrors the three fallbacks of SCC_ENGINE_NAME (src/strings.cpp): the cached
 * custom name, the CBID_VEHICLE_NAME callback, and info.string_id. Testing
 * info.string_id alone was wrong: a NewGRF vehicle whose name comes from the
 * name callback keeps string_id == STR_UNDEFINED, so every vehicle prototype of
 * such a set was classified as "nameless" and the representative-engine lookup
 * found no candidate at all (the whole fix was a no-op, byte for byte identical
 * to the behaviour before it).
 *
 * @param engine Prototype to test.
 * @return True if {ENGINE} can produce a real name for it.
 */
static bool R3REngineHasDisplayName(EngineID engine)
{
	const Engine *e = Engine::Get(engine);
	/* Fallback 1: a cached (custom) name, only used while the engine is enabled. */
	if (!e->name.empty() && e->IsEnabled()) return true;

	/* Fallbacks 2+3, 4th attempt (2026-11-15): run {ENGINE} for real instead of
	 * guessing from callback_mask. A hidden NewGRF articulated-part prototype may
	 * register CBID_VEHICLE_NAME and still return no usable name; SCC_ENGINE_NAME
	 * then falls through to info.string_id == STR_UNDEFINED and this very window
	 * renders "(undefined string)". Testing the callback bit alone therefore
	 * reported "named" for exactly the prototypes that cannot render a name. */
	const std::string rendered = GetString(STR_ENGINE_NAME, PackEngineNameDParam(engine, EngineNameContext::VehicleDetails));
	return !rendered.empty() && rendered != GetString(STR_UNDEFINED);
}

static bool R3RDetailsNeedsRepresentativeEngine(const Train *v)
{
	/* R3R (KI-640): a promoted hidden articulated part. Its prototype cannot
	 * render a name at all, so {ENGINE} yields "(undefined string)" regardless of
	 * which unit of the chain the details window was opened on -- and the info tab
	 * picks the engine/wagon branch from railveh_type alone (TrainDetailsInfoTab),
	 * it never requires the front-engine role. Test this unconditionally: gating it
	 * behind IsFrontEngine() made the whole fix a no-op whenever the window was
	 * opened on a section that does not hold the head role. */
	if (!R3REngineHasDisplayName(v->engine_type)) return true;

	/* A (named) wagon promoted to the engine role by an in-depot reversal. */
	return v->IsFrontEngine() && RailVehInfo(v->engine_type)->railveh_type == RailVehicleType::Wagon;
}

/**
 * R3R (KI-640, round 449): the *unit* that represents the chain in the details
 * window -- the original articulated parent after a C-2 reversal, else v itself.
 *
 * R3RConsistRepresentativeEngine() only exposes its prototype. The info tab also
 * renders build year / value / max speed / reliability on the very same row, and
 * all of them were still read from v (the promoted hidden articulated part)
 * while the name already came from the parent, so one row mixed two prototypes.
 */
static const Train *R3RConsistRepresentativeUnit(const Train *v)
{
	if (!R3RDetailsNeedsRepresentativeEngine(v)) return v;

	const Train *named = nullptr;
	/* Walk from the chain head, not from v: the details window may have been
	 * opened on any section, while the named prototype (the original articulated
	 * parent) sits at the tail after a reversal. */
	for (const Train *u = Train::From(v->First()); u != nullptr; u = u->Next()) {
		if (!R3REngineHasDisplayName(u->engine_type)) continue;
		/* Prefer a real engine prototype, fall back to any named section. */
		if (RailVehInfo(u->engine_type)->railveh_type != RailVehicleType::Wagon) { named = u; break; }
		if (named == nullptr) named = u;
	}
	return named != nullptr ? named : v;
}

static EngineID R3RConsistRepresentativeEngine(const Train *v)
{
	const bool needs = R3RDetailsNeedsRepresentativeEngine(v);

	/* R3R (KI-640 probe): must sit BEFORE the early return. It used to sit after
	 * it, so "no R3R-NAME line in the log" could not be told apart from "returned
	 * v->engine_type immediately" -- that ambiguity cost three rounds. needs= now
	 * separates "function never called" from "called but no representative needed".
	 * fe = head role, sid = prototype string id (2 == STR_UNDEFINED, nameless),
	 * cb = has a name callback, nm = R3REngineHasDisplayName()'s verdict. */
	{
		static uint32_t seen[16] = {};
		static int n_seen = 0;
		bool known = false;
		for (int i = 0; i < n_seen; i++) {
			if (seen[i] == v->index.base()) { known = true; break; }
		}
		if (!known && n_seen < 16) {
			seen[n_seen++] = v->index.base();
		}
	}

	if (!needs) return v->engine_type;

	const EngineID rep = R3RConsistRepresentativeUnit(v)->engine_type;
	return rep;
}

/**
 * R3R (KI-640, 口径甲): is this unit a mixed chain head, i.e. a wagon (or a hidden
 * articulated part) that was promoted to the engine role by an in-depot reversal?
 *
 * The capacity tab normally lists one line per unit. For a mixed head the head
 * unit alone usually carries nothing (or is an articulated part with a zero
 * capacity), so its line came out empty and fell back to "none". In that case
 * the whole chain is summarised on the single head line instead.
 */
static bool R3RDetailsWholeConsistCapacity(const Train *v)
{
	return R3RDetailsNeedsRepresentativeEngine(v);
}

/**
 * Draw the details info tab for the given vehicle at the given position
 *
 * @param v     current vehicle
 * @param left  The left most coordinate to draw
 * @param right The right most coordinate to draw
 * @param y     The y coordinate
 */
static void TrainDetailsInfoTab(const Train *v, int left, int right, int y, uint8_t line_number)
{
	const RailVehicleInfo *rvi = RailVehInfo(v->engine_type);
	/* R3R (KI-640, round 449): this row already takes its NAME from the
	 * representative unit (the original articulated parent), while build year,
	 * value, max speed and reliability were still read from v -- the promoted
	 * hidden articulated part. One row therefore mixed two prototypes. Read all
	 * four from the same unit the name comes from. rep == v for every ordinary
	 * vehicle, so both paths stay byte-for-byte identical there. */
	const Train *const rep = R3RConsistRepresentativeUnit(v);
	const RailVehicleInfo *const rep_rvi = RailVehInfo(rep->engine_type);

	/* R3R (KI-640 probe): proves the details window really draws through here.
	 * Without it, "R3R-NAME never shows up" could equally mean "the window was
	 * never opened", which is exactly the doubt left after round 448.
	 * rep= is the representative unit resolved above (== eng= when no redirect). */
	{
		static uint32_t seen[16] = {};
		static int n_seen = 0;
		const uint32_t key = v->index.base() * 4 + line_number;
		bool known = false;
		for (int i = 0; i < n_seen; i++) {
			if (seen[i] == key) { known = true; break; }
		}
		if (!known && n_seen < 16) {
			seen[n_seen++] = key;
		}
	}

	auto get_speed_of = [&](const Train *u, const RailVehicleInfo *u_rvi) -> uint16_t {
		const bool show_speed = !UsesWagonOverride(u) && (_settings_game.vehicle.wagon_speed_limits || u_rvi->railveh_type != RailVehicleType::Wagon);
		return show_speed ? GetVehicleProperty(u, PROP_TRAIN_SPEED, u_rvi->max_speed) : 0;
	};
	auto get_speed = [&]() -> uint16_t { return get_speed_of(v, rvi); };

	format_buffer buffer;
	auto draw = [&]<typename... T>(StringID str, T&&... params) {
		AppendStringInPlace(buffer, str, std::forward<T>(params)...);
		DrawString(left, right, y, buffer);
	};

	if (rvi->railveh_type == RailVehicleType::Wagon) {
		auto name_param = PackEngineNameDParam(R3RConsistRepresentativeEngine(v), EngineNameContext::VehicleDetails);
		uint16_t speed = get_speed();
		if (speed > 0) {
			draw(STR_VEHICLE_DETAILS_TRAIN_WAGON_VALUE_AND_SPEED, name_param, v->value, speed);
		} else {
			draw(STR_VEHICLE_DETAILS_TRAIN_WAGON_VALUE, name_param, v->value);
		}
	} else {
		switch (line_number) {
			case 0: {
				auto name_param = PackEngineNameDParam(R3RConsistRepresentativeEngine(v), EngineNameContext::VehicleDetails);
				/* R3R (KI-640): year / value / speed belong to the unit named on
				 * this row, i.e. the representative unit -- not to v. */
				uint16_t speed = get_speed_of(rep, rep_rvi);
				if (speed > 0) {
					draw(STR_VEHICLE_DETAILS_TRAIN_ENGINE_BUILT_AND_VALUE_AND_SPEED, name_param, rep->build_year, rep->value, speed);
				} else {
					draw(STR_VEHICLE_DETAILS_TRAIN_ENGINE_BUILT_AND_VALUE, name_param, rep->build_year, rep->value);
				}
				break;
			}

			case 1:
				/* R3R (KI-640): reliability is a prototype property, so it must come
				 * from the same prototype as the name; breakdowns stay per vehicle. */
				draw(STR_VEHICLE_INFO_RELIABILITY_BREAKDOWNS, ToPercent16(rep->reliability), ToPercent16(rep->GetEngine()->reliability), v->breakdowns_since_last_service);
				break;

			case 2: {
				StringID breakdown_status;
				StringParameter p1{};
				StringParameter p2{};

				if (v->breakdown_ctr == 1) {
					if (_settings_game.vehicle.improved_breakdowns) {
						breakdown_status = STR_VEHICLE_STATUS_BROKEN_DOWN_VEL_SHORT;
						p1 = STR_BREAKDOWN_TYPE_CRITICAL + v->breakdown_type;
						if (v->breakdown_type == BREAKDOWN_LOW_SPEED) {
							p2 = std::min<int>(v->First()->GetCurrentMaxSpeed(), v->breakdown_severity);
						} else if (v->breakdown_type == BREAKDOWN_LOW_POWER) {
							p2 = v->breakdown_severity * 100 / 256;
						}
					} else {
						breakdown_status = STR_VEHICLE_STATUS_BROKEN_DOWN;
					}
				} else {
					if (v->flags.Test(VehicleRailFlag::NeedRepair)) {
						breakdown_status = STR_NEED_REPAIR;
						p1 = GetTrainVehicleMaxSpeed(v, v->GetEngine()->VehInfo<RailVehicleInfo>(), v->First());
					} else {
						breakdown_status = STR_RUNNING;
					}
				}
				draw(STR_CURRENT_STATUS, breakdown_status, std::move(p1), std::move(p2));
				break;
			}

			default:
				NOT_REACHED();
		}
	}
}

/**
 * Draw the details capacity tab for the given vehicle at the given position
 *
 * @param item  Data to draw
 * @param left  The left most coordinate to draw
 * @param right The right most coordinate to draw
 * @param y     The y coordinate
 */
static void TrainDetailsCapacityTab(const CargoSummaryItem *item, int left, int right, int y)
{
	std::string str;
	if (!IsValidCargoType(item->cargo)) {
		/* Draw subtype only */
		str = GetString(STR_VEHICLE_INFO_NO_CAPACITY, item->subtype);
	} else if (FreightWagonMult(item->cargo) > 1) {
		str = GetString(STR_VEHICLE_INFO_CAPACITY_MULT, item->cargo, item->capacity, item->subtype, _settings_game.vehicle.freight_trains);
	} else {
		str = GetString(STR_VEHICLE_INFO_CAPACITY, item->cargo, item->capacity, item->subtype);
	}
	DrawString(left, right, y, str);
}

/**
 * R3R (KI-640, round 450C-3 probe): after a depot reversal the capacity tab came
 * out as "none" while weight and power stayed correct.
 *
 * Every display-side explanation was ruled out: whole_consist is true for such a
 * chain (its head prototype is a nameless articulated part), so the summary in
 * #GetCargoSummaryOfArticulatedVehicle already walks the whole physical chain and
 * the parent unit is included. What is left is the data itself -- CCF_ARRANGE
 * allows ConsistChangeFlag::Capacity (train.h:83), so the reversal commit points
 * re-derive u->cargo_cap from Engine::DetermineCapacity(u) (train_cmd.cpp:614-623)
 * while the group roles have already moved. This prints the raw per-unit state
 * once per (head, capacity fingerprint), so the log alone decides whether the
 * zero is display-only or a real loss of cargo capacity.
 *
 * Read-only.
 */
/**
 * Collects the cargo transported
 * @param v Vehicle to process
 * @param summary Space for the result
 */
static void GetCargoSummaryOfArticulatedVehicle(const Train *v, CargoSummary &summary)
{
	summary.clear();

	/* R3R (KI-640, 口径甲): a mixed chain head (engine role on a wagon
	 * prototype, see R3RDetailsWholeConsistCapacity) is summarised over the
	 * whole chain, and its callers only emit that single line. The head unit of
	 * such a chain is a carriage -- frequently an articulated part with
	 * cargo_cap 0 -- so the per-unit summary used to come out empty and the
	 * capacity tab showed "none". */
	const bool whole_consist = R3RDetailsWholeConsistCapacity(v);

	auto add_unit = [&summary](const Train *u) {
		if (!u->GetEngine()->CanCarryCargo()) return;

		CargoSummaryItem new_item;
		new_item.cargo = u->cargo_cap > 0 ? u->cargo_type : INVALID_CARGO;
		new_item.subtype = GetCargoSubtypeText(u);
		if (new_item.cargo == INVALID_CARGO && new_item.subtype == STR_EMPTY) return;

		auto item = std::ranges::find(summary, new_item);
		if (item == std::end(summary)) {
			item = summary.emplace(std::end(summary));
			item->cargo = new_item.cargo;
			item->subtype = new_item.subtype;
			item->capacity = 0;
			item->amount = 0;
			item->source = StationID::Invalid();
		}

		item->capacity += u->cargo_cap;
		item->amount += u->cargo.StoredCount();
		if (item->source == StationID::Invalid()) item->source = u->cargo.GetFirstStation();

		/* R3R (第 620 轮): 载具详情要显示载货的来源与目的地，按 (来源, 目的地) 聚合。
		 * 只统计已经装上车的那部分（StoredCount，不含预订待装货物），与上面 amount 一致。 */
		uint remaining = u->cargo.StoredCount();
		for (const CargoPacket *cp : *u->cargo.Packets()) {
			if (remaining == 0) break;
			const uint take = std::min<uint>(remaining, cp->Count());
			if (take == 0) continue;
			remaining -= take;
			const StationID src = cp->GetFirstStation();
			const StationID dst = cp->GetDestination();
			bool merged = false;
			for (CargoSummaryFlow &flow : item->flows) {
				if (flow.source == src && flow.destination == dst) {
					flow.amount += take;
					merged = true;
					break;
				}
			}
			if (!merged) item->flows.push_back({ src, dst, take });
		}
	};

	if (whole_consist) {
		for (const Train *u = v; u != nullptr; u = u->Next()) add_unit(u);
		
		return;
	}

	do {
		add_unit(v);
	} while ((v = v->Next()) != nullptr && v->IsArticGroupMember());
}

/**
 * R3R (第 629 轮, KI-862): number of lines the cargo tab uses for one articulated vehicle.
 *
 * Collapsed (default): each cargo item is one line (amount only). Expanded: one line
 * per source -> destination flow. Mirrors R3RDrawCargoTabLine() row for row.
 */
static uint R3RGetCargoTabLineCount(const CargoSummary &summary, bool expanded)
{
	uint lines = 0;
	for (const CargoSummaryItem &item : summary) {
		if (IsValidCargoType(item.cargo) && item.amount > 0 && !item.flows.empty()) {
			lines += expanded ? static_cast<uint>(item.flows.size()) : 1;
		} else {
			lines += 1;
		}
	}
	return std::max<uint>(1, lines);
}

/** R3R (第 629 轮, KI-862): build the one-line "from A to B" string of one flow. */
static std::string R3RGetCargoFlowString(const CargoSummaryItem *item, const CargoSummaryFlow *flow)
{
	const bool src_any = (flow->source == StationID::Invalid());
	const bool dst_any = (flow->destination == StationID::Invalid());
	if (src_any && dst_any) {
		return GetString(STR_VEHICLE_DETAILS_CARGO_FLOW_ANY_ANY, item->cargo, flow->amount);
	} else if (src_any) {
		return GetString(STR_VEHICLE_DETAILS_CARGO_FLOW_FROM_ANY, item->cargo, flow->amount, flow->destination);
	} else if (dst_any) {
		return GetString(STR_VEHICLE_DETAILS_CARGO_FLOW_TO_ANY, item->cargo, flow->amount, flow->source);
	}
	return GetString(STR_VEHICLE_DETAILS_CARGO_FLOW, item->cargo, flow->amount, flow->source, flow->destination);
}

/**
 * R3R (第 629 轮, KI-862): draw one line (by flattened line index) of the cargo tab
 * for one articulated vehicle. Mirrors R3RGetCargoTabLineCount() row for row.
 */
static void R3RDrawCargoTabLine(const CargoSummary &summary, uint line, int left, int right, int y, bool expanded)
{
	for (const CargoSummaryItem &item : summary) {
		if (IsValidCargoType(item.cargo) && item.amount > 0 && !item.flows.empty()) {
			const uint count = expanded ? static_cast<uint>(item.flows.size()) : 1;
			if (line < count) {
				const Dimension arrow = GetSpriteSize(SPR_ARROW_DOWN);
				const int arrow_y = y + std::max(0, ((int)GetCharacterHeight(FontSize::Normal) - (int)arrow.height) / 2);
				int text_left = left;
				if (!expanded) {
					DrawSprite(SPR_ARROW_RIGHT, PAL_NONE, left, arrow_y);
					text_left += arrow.width + 2;
					TrainDetailsCargoTab(&item, text_left, right, y);
				} else {
					if (line == 0) DrawSprite(SPR_ARROW_DOWN, PAL_NONE, left, arrow_y);
					text_left += arrow.width + 2;
					DrawString(text_left, right, y, R3RGetCargoFlowString(&item, &item.flows[line]), TextColour::LightBlue);
				}
				return;
			}
			line -= count;
		} else {
			if (line == 0) {
				TrainDetailsCargoTab(&item, left, right, y);
				return;
			}
			line -= 1;
		}
	}
	DrawString(left, right, y, STR_QUANTITY_N_A, TextColour::LightBlue);
}

/**
 * Get the length of an articulated vehicle.
 * @param v the vehicle to get the length of.
 * @return the length in pixels.
 */
static uint GetLengthOfArticulatedVehicle(const Train *v)
{
	uint length = 0;

	do {
		length += v->GetDisplayImageWidth();
	} while ((v = v->Next()) != nullptr && v->IsArticGroupMember());

	return length;
}

/**
 * Determines the number of lines in the train details window
 * @param veh_id Train
 * @param det_tab Selected details tab
 * @return Number of line
 */
int GetTrainDetailsWndVScroll(VehicleID veh_id, TrainDetailsWindowTabs det_tab)
{
	int num = 0;

	/* R3R (第 653 轮, 需求3): 列车详情「排程」页，每段固定 4 行（段头 + 自有/分配/借用）。 */
	if (det_tab == TDW_TAB_SCHEDULE) {
		const Train *const t = Train::Get(veh_id);
		return static_cast<int>(R3RGetChainSegmentSchedules(t).size()) * 4;
	}

	if (det_tab == TDW_TAB_TOTALS) { // Total cargo tab
		CargoArray max_cargo{};
		for (const Vehicle *v = Vehicle::Get(veh_id); v != nullptr; v = v->Next()) {
			max_cargo[v->cargo_type] += v->cargo_cap;
		}

		num = max_cargo.GetCount();
		num += 2; // needs two more because first line is description string and we have the feeder share
	} else if (det_tab == TDW_TAB_PERF) {
		num = 1; // empty and full weights
		if (_settings_game.vehicle.train_acceleration_model != AccelerationModel::Original) {
			num += 3; // needs three more: speed, power/weight ratio, TE/weight ratio
		}
		/* R3R (第 567 轮, 任务 2): 移动闭塞的两行，必须与 DrawTrainDetails 的条件**逐字一致**。
		 * 那里是固定两行（区间外第二行显示 `-`），所以这里也是无条件 +2。 */
		if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC) num += 2;
	} else {
		for (const Train *v = Train::Get(veh_id); v != nullptr; v = v->GetNextVehicle()) {
			GetCargoSummaryOfArticulatedVehicle(v, _cargo_summary);
			/* R3R (第 629 轮, KI-862): 货物页默认每节车一行装载量，展开后按货包分行；
			 * 行数必须与 DrawTrainDetails 同源。 */
			num += (det_tab == TDW_TAB_CARGO) ? R3RGetCargoTabLineCount(_cargo_summary, R3RIsCargoFlowExpanded(v)) : std::max(1u, (unsigned)_cargo_summary.size());

			uint length = GetLengthOfArticulatedVehicle(v);
			if (length > (uint)ScaleSpriteTrad(TRAIN_DETAILS_MAX_INDENT)) num++;

			/* R3R (KI-640, 甲): a mixed head contributes exactly one line that
			 * already covers the whole chain, mirroring DrawTrainDetails. */
			if (R3RDetailsWholeConsistCapacity(v)) break;
		}
		if (det_tab == 1) num += 2 * Train::Get(veh_id)->tcache.cached_num_engines;
	}

	return num;
}

/* R3R (第 567 轮, 任务 2): 移动闭塞属性的只读查询，定义在 `train_cmd.cpp`。
 *
 * 手写 extern 而不加到 `train.h`：本树 ninja 的头文件依赖表已失效（KI-15），
 * 改 `.h` 会把一次两分钟的增量变成四十分钟的全量；而这两个查询不需要改任何签名。
 * 本文件对 `vehicle_gui.cpp` 的 `DrawTrainDetails` 等也是同样的做法。 */
extern bool R3RIsInMovingBlockSection(const Train *v);
extern int R3RGetMovingBlockAllowedSpeed(const Train *v);

/**
 * Draw the details for the given vehicle at the given position
 *
 * @param v     current vehicle
 * @param r     the Rect to draw within
 * @param vscroll_pos Position of scrollbar
 * @param vscroll_cap Number of lines currently displayed
 * @param det_tab Selected details tab
 */
/** R3R (第 653 轮, 需求3): 段头显示名（段行名优先，空则退回车辆名）。 */
static std::string R3RDetailsSegmentDisplayName(const Vehicle *seg)
{
	if (seg == nullptr) return std::string();
	std::string name = R3RSegmentSectionName(seg);
	if (name.empty()) name = GetString(STR_VEHICLE_NAME, seg->index.base());
	return name;
}

/**
 * R3R (第 653 轮, 需求3): 列车详情「排程」页。
 * 每个段固定 4 行：段头（第 k/N 段 + 名字 + 车号）、自有排程、分配排程、借用排程。
 * 行数必须与 GetTrainDetailsWndVScroll() 的 TDW_TAB_SCHEDULE 分支一致。
 */
static void DrawR3RTrainDetailsScheduleTab(const Train *v, const Rect &r, int vscroll_pos, uint16_t vscroll_cap)
{
	const int line_height = r.Height();
	const int text_y_offset = (line_height - GetCharacterHeight(FontSize::Normal)) / 2;
	const std::vector<R3RSegmentScheduleInfo> segs = R3RGetChainSegmentSchedules(v);

	int li = 0;
	for (const R3RSegmentScheduleInfo &info : segs) {
		const Vehicle *const seg = info.seg;
		for (int kind = 0; kind < 4; kind++, li++) {
			const int rel = li - vscroll_pos;
			if (rel < 0 || rel >= static_cast<int>(vscroll_cap)) continue;
			const int y = r.top + rel * line_height + text_y_offset;
			if (kind == 0) {
				const std::string segname = R3RDetailsSegmentDisplayName(seg);
				const std::string text = GetString(STR_VEHICLE_DETAILS_SCHEDULE_SEGMENT, info.index, info.total, segname,
						(seg != nullptr) ? R3RSegmentSectionUnitNumber(seg) : static_cast<UnitID>(0));
				DrawString(r.left, r.right, y, text);
				continue;
			}
			const OrderList *ol = nullptr;
			StringID str = STR_EMPTY;
			switch (kind) {
				case 1:
					ol = info.own;
					str = STR_VEHICLE_DETAILS_SCHEDULE_OWN;
					break;
				case 2:
					ol = info.assigned;
					str = info.assigned_parked ? STR_VEHICLE_DETAILS_SCHEDULE_ASSIGNED_PARKED : STR_VEHICLE_DETAILS_SCHEDULE_ASSIGNED;
					break;
				default:
					ol = info.borrowed;
					str = STR_VEHICLE_DETAILS_SCHEDULE_BORROWED;
					break;
			}
			const std::string label = (ol != nullptr) ? R3RScheduleLabelOf(ol) : GetString(STR_VEHICLE_DETAILS_SCHEDULE_NONE);
			const TextColour colour = (ol != nullptr) ? TextColour::Black : TextColour::Grey;
			DrawString(r.left, r.right, y, GetString(str, label), colour);
		}
	}
}

void DrawTrainDetails(const Train *v, const Rect &r, int vscroll_pos, uint16_t vscroll_cap, TrainDetailsWindowTabs det_tab)
{
	bool rtl = _current_text_dir == TD_RTL;
	int line_height = r.Height();
	int sprite_y_offset = line_height / 2;
	int text_y_offset = (line_height - GetCharacterHeight(FontSize::Normal)) / 2;

	/* R3R (第 653 轮, 需求3): 「排程」页单独画，不复用货物页的逐车循环。 */
	if (det_tab == TDW_TAB_SCHEDULE) {
		DrawR3RTrainDetailsScheduleTab(v, r, vscroll_pos, vscroll_cap);
		return;
	}

	/* draw the first 3 details tabs */
	if (det_tab != TDW_TAB_TOTALS && det_tab != TDW_TAB_PERF) {
		Direction dir = rtl ? Direction::E : Direction::W;
		/* R3R (round 646/647): when the chain spans companies, mark each row
		 * (articulated vehicle group) with the company colour of its owner. The
		 * marker sits in its own reserved column in front of the sprites so it
		 * never overlaps the vehicle image. */
		const bool r3r_mixed_chain = R3RChainHasMultipleOwners(v);
		const int r3r_marker_w = std::max(2, ScaleSpriteTrad(3));
		const int r3r_marker_h = std::max(4, ScaleSpriteTrad(8));
		const int r3r_marker_reserve = r3r_mixed_chain ? (r3r_marker_w + 3) : 0;
		int x = rtl ? (r.right - r3r_marker_reserve) : (r.left + r3r_marker_reserve);
		uint8_t line_number = 0;
		for (; v != nullptr && vscroll_pos > -vscroll_cap; v = v->GetNextVehicle()) {
			GetCargoSummaryOfArticulatedVehicle(v, _cargo_summary);
			const bool r3r_cargo_expanded = R3RIsCargoFlowExpanded(v);

			/* Draw sprites */
			uint dx = 0;
			int px = x;
			const Train *u = v;
			do {
				Point offset;
				int width = u->GetDisplayImageWidth(&offset);
				if (vscroll_pos <= 0 && vscroll_pos > -vscroll_cap && line_number == 0) {
					int pitch = 0;
					const Engine *e = Engine::Get(v->engine_type);
					if (e->GetGRF() != nullptr) {
						pitch = ScaleSpriteTrad(e->GetGRF()->traininfo_vehicle_pitch);
					}
					PaletteID pal = v->vehstatus.Test(VehState::Crashed) ? PALETTE_CRASH : GetVehiclePalette(u);
					VehicleSpriteSeq seq;
					u->GetImage(dir, EngineImageType::InDetails, &seq);
					seq.Draw(px + (rtl ? -offset.x : offset.x), r.top - line_height * vscroll_pos + sprite_y_offset + pitch, pal, v->vehstatus.Test(VehState::Crashed));
				}
				px += rtl ? -width : width;
				dx += width;
				u = u->Next();
			} while (u != nullptr && u->IsArticGroupMember());

			/* One company-colour marker per details row, in the reserved column. */
			if (r3r_mixed_chain && vscroll_pos <= 0 && vscroll_pos > -vscroll_cap && line_number == 0) {
				int pitch = 0;
				const Engine *e = Engine::Get(v->engine_type);
				if (e->GetGRF() != nullptr) pitch = ScaleSpriteTrad(e->GetGRF()->traininfo_vehicle_pitch);
				const int row_y = r.top - line_height * vscroll_pos + sprite_y_offset + pitch;
				const int frame_x = rtl ? (r.right - r3r_marker_w) : (r.left + 1);
				R3RDrawCompanyOwnerFrame(v->owner, frame_x, row_y - r3r_marker_h / 2, r3r_marker_w, r3r_marker_h);
			}

			bool separate_sprite_row = (dx > (uint)ScaleSpriteTrad(TRAIN_DETAILS_MAX_INDENT));
			if (separate_sprite_row) {
				vscroll_pos--;
				dx = 0;
			}

			int sprite_width = std::max<int>(dx, ScaleSpriteTrad(TRAIN_DETAILS_MIN_INDENT)) + WidgetDimensions::scaled.hsep_normal;
			Rect dr = r.Indent(sprite_width + r3r_marker_reserve, rtl);
			uint num_lines = (det_tab == TDW_TAB_CARGO) ? R3RGetCargoTabLineCount(_cargo_summary, r3r_cargo_expanded) : std::max(1u, (unsigned)_cargo_summary.size());
			for (uint i = 0; i < num_lines;) {
				if (vscroll_pos <= 0 && vscroll_pos > -vscroll_cap) {
					int py = r.top - line_height * vscroll_pos + text_y_offset;
					if (i > 0 || separate_sprite_row) {
						if (vscroll_pos != 0) GfxFillRect(r.WithY(py - WidgetDimensions::scaled.matrix.top - 1, py - WidgetDimensions::scaled.matrix.top), GetColourGradient(Colours::Grey, Shade::Light));
					}
					switch (det_tab) {
						case TDW_TAB_CARGO:
							R3RDrawCargoTabLine(_cargo_summary, i, dr.left, dr.right, py, r3r_cargo_expanded);
							break;

						case TDW_TAB_INFO:
							if (i == 0) TrainDetailsInfoTab(v, dr.left, dr.right, py, line_number);
							break;

						case TDW_TAB_CAPACITY:
							if (i < _cargo_summary.size()) {
								TrainDetailsCapacityTab(&_cargo_summary[i], dr.left, dr.right, py);
							} else {
								DrawString(dr.left, dr.right, py, GetString(STR_VEHICLE_INFO_NO_CAPACITY, STR_EMPTY));
							}
							break;

						default: NOT_REACHED();
					}
				}
				if (det_tab != 1 || line_number >= (Train::From(v)->IsWagon() ? 0 : 2)) {
					line_number = 0;
					i++;
				} else {
					line_number++;
				}
				vscroll_pos--;
			}

			/* R3R (KI-640, 甲): the mixed head line already summarises the whole
			 * chain, so the remaining units are not listed. Must match the line
			 * count produced by GetTrainDetailsWndVScroll. */
			if (R3RDetailsWholeConsistCapacity(v)) break;
		}
	} else if (det_tab == TDW_TAB_PERF) {
		int y = r.top;
		int empty_weight = 0;
		int loaded_weight = 0;
		for (const Train *u = v; u != nullptr; u = u->Next()) {
			const auto weight_without_cargo = u->GetWeightWithoutCargo();
			empty_weight  += weight_without_cargo;
			loaded_weight += weight_without_cargo + u->GetCargoWeight(u->cargo_cap);
		}

		if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
			DrawString(r.left, r.right, y + text_y_offset, GetString(STR_VEHICLE_DETAILS_TRAIN_TOTAL_WEIGHT, empty_weight, loaded_weight));
			y += line_height;
		}

		if (_settings_game.vehicle.train_acceleration_model != AccelerationModel::Original) {
			if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
				const int empty_max_speed = GetTrainEstimatedMaxAchievableSpeed(v, empty_weight, v->GetDisplayMaxSpeed());
				const int loaded_max_speed = GetTrainEstimatedMaxAchievableSpeed(v, loaded_weight, v->GetDisplayMaxSpeed());
				DrawString(r.left, r.right, y + text_y_offset, GetString(STR_VEHICLE_DETAILS_TRAIN_MAX_SPEED, empty_max_speed, loaded_max_speed));
				y += line_height;
			}

			if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
				const int64_t empty_power_weight_ratio = GetTrainPowerToWeightRatio(v, empty_weight);
				const int64_t loaded_power_weight_ratio = GetTrainPowerToWeightRatio(v, loaded_weight);
				DrawString(r.left, r.right, y + text_y_offset, GetString(STR_VEHICLE_DETAILS_TRAIN_POWER_WEIGHT_RATIO, empty_power_weight_ratio, loaded_power_weight_ratio));
				y += line_height;
			}

			if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
				const int64_t empty_force_weight_ratio = GetTrainMaxTractiveEffortToWeightRatio(v, empty_weight);
				const int64_t loaded_force_weight_ratio = GetTrainMaxTractiveEffortToWeightRatio(v, loaded_weight);
				DrawString(r.left, r.right, y + text_y_offset, GetString(STR_VEHICLE_DETAILS_TRAIN_TE_WEIGHT_RATIO, empty_force_weight_ratio, loaded_force_weight_ratio));
				y += line_height;
			}
		}

		/* R3R (第 567 轮, 任务 2): 移动闭塞属性。
		 *
		 * 只在真实制动下显示 —— 其余制动模型里「移动闭塞区间开始」指令根本无法插入
		 * （M1 的插入校验），显示"否"只会让人以为功能坏了。
		 *
		 * 两行的行数是**固定**的（区间外第二行显示 `-`），而不是"区间内才多一行"：
		 * `GetTrainDetailsWndVScroll()` 与这里必须逐行对应，条件一旦不一致，
		 * 滚动条的总行数就会与实际绘制对不上（内容上下错位）。
		 * 「允许最高运行速度」取的是授权曲线上的值（`R3RMBRefSpeed`），
		 * 也就是"我现在被允许跑多快"，与移动闭塞的核心机制是同一个数。 */
		if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC) {
			const bool r3r_mb_active = R3RIsInMovingBlockSection(v);
			if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
				DrawString(r.left, r.right, y + text_y_offset,
						r3r_mb_active ? STR_VEHICLE_DETAILS_R3R_MB_SECTION_YES : STR_VEHICLE_DETAILS_R3R_MB_SECTION_NO);
				y += line_height;
			}
			if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
				const int r3r_mb_speed = R3RGetMovingBlockAllowedSpeed(v);
				if (r3r_mb_active && r3r_mb_speed > 0) {
					DrawString(r.left, r.right, y + text_y_offset, GetString(STR_VEHICLE_DETAILS_R3R_MB_ALLOWED_SPEED, (uint)r3r_mb_speed));
				} else {
					DrawString(r.left, r.right, y + text_y_offset, STR_VEHICLE_DETAILS_R3R_MB_ALLOWED_SPEED_NA);
				}
				y += line_height;
			}
		}
	} else {
		int y = r.top;
		CargoArray act_cargo{};
		CargoArray max_cargo{};
		Money feeder_share = 0;

		for (const Train *u = v; u != nullptr; u = u->Next()) {
			act_cargo[u->cargo_type] += u->cargo.StoredCount();
			max_cargo[u->cargo_type] += u->cargo_cap;
			feeder_share             += u->cargo.GetFeederShare();
		}

		if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
			DrawString(r.left, r.right, y + text_y_offset, STR_VEHICLE_DETAILS_TRAIN_TOTAL_CAPACITY_TEXT);
			y += line_height;
		}

		/* Indent the total cargo capacity details */
		Rect ir = r.Indent(WidgetDimensions::scaled.hsep_indent, rtl);
		for (const CargoSpec *cs : _sorted_cargo_specs) {
			CargoType c = cs->Index();
			if (max_cargo[c] > 0 && --vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
				format_buffer str;
				if (FreightWagonMult(c) > 1) {
					AppendStringInPlace(str, STR_VEHICLE_DETAILS_TRAIN_TOTAL_CAPACITY_MULT, c, act_cargo[c], c, max_cargo[c], _settings_game.vehicle.freight_trains);
				} else {
					AppendStringInPlace(str, STR_VEHICLE_DETAILS_TRAIN_TOTAL_CAPACITY, c, act_cargo[c], c, max_cargo[c]);
				}
				DrawString(ir.left, ir.right, y + text_y_offset, str);
				y += line_height;
			}
		}

		if (--vscroll_pos < 0 && vscroll_pos >= -vscroll_cap) {
			DrawString(r.left, r.right, y + text_y_offset, GetString(STR_VEHICLE_INFO_FEEDER_CARGO_VALUE, feeder_share));
		}
	}
}

/**
 * R3R (第 629 轮, KI-862): click on the cargo tab to expand/collapse the origin-destination
 * flows of the clicked wagon. Coordinates mirror DrawTrainDetails() exactly, including the
 * optional separate sprite row and the scroll offset. Returns true when the state changed
 * (the caller should repaint, and OnPaint recomputes the scrollbar line count).
 */
bool R3RTrainDetailsCargoRowClick(VehicleID veh_id, Rect r, int line_height, int vscroll_pos, uint16_t vscroll_cap, Point pt)
{
	const Vehicle *const vv = Vehicle::GetIfValid(veh_id);
	if (vv == nullptr || vv->type != VehicleType::Train) return false;
	const Train *const first = Train::From(vv);
	/* R3R (第 630 轮续, KI-865): `r` is the whole matrix area and `line_height`
	 * the row pitch. Previously the caller passed a one-line-tall rect, so every
	 * click below the first visible row was rejected as out of bounds -- only
	 * whichever wagon happened to be in the top row could be expanded. */
	if (line_height <= 0 || pt.y < r.top || pt.y > r.bottom) return false;
	const int click_row = (pt.y - r.top) / line_height;
	if (click_row < 0 || click_row >= (int)vscroll_cap) return false;

	int scroll = vscroll_pos;
	for (const Train *cur = first; cur != nullptr; cur = cur->GetNextVehicle()) {
		if (scroll <= -(int)vscroll_cap) break;
		GetCargoSummaryOfArticulatedVehicle(cur, _cargo_summary);

		bool can_expand = false;
		for (const CargoSummaryItem &item : _cargo_summary) {
			if (IsValidCargoType(item.cargo) && item.amount > 0 && !item.flows.empty()) {
				can_expand = true;
				break;
			}
		}
		const bool expanded = R3RIsCargoFlowExpanded(cur);
		const uint32_t key = cur->index.base();
		auto toggle = [&]() -> bool {
			if (!can_expand) return false;
			if (expanded) {
				_r3r_expanded_cargo_wagons.erase(key);
			} else {
				_r3r_expanded_cargo_wagons.insert(key);
			}
			return true;
		};
		auto is_click_row = [&](int s) {
			return s <= 0 && s > -(int)vscroll_cap && -s == click_row;
		};

		uint dx = 0;
		const Train *u = cur;
		do {
			Point offset;
			const int width = u->GetDisplayImageWidth(&offset);
			dx += width;
			u = u->Next();
		} while (u != nullptr && u->IsArticGroupMember());
		const bool separate_sprite_row = (dx > (uint)ScaleSpriteTrad(TRAIN_DETAILS_MAX_INDENT));
		/* R3R (第 630 轮, KI-865): with a separate sprite row, the wagon picture row
		 * is clickable too (players naturally click the picture, not the tiny text
		 * line below it). */
		if (separate_sprite_row) {
			if (is_click_row(scroll)) return toggle();
			scroll--;
		}

		const uint num_lines = R3RGetCargoTabLineCount(_cargo_summary, expanded);
		for (uint i = 0; i < num_lines; i++) {
			if (is_click_row(scroll)) return toggle();
			scroll--;
		}
		if (R3RDetailsWholeConsistCapacity(cur)) break;
	}
	return false;
}

/**
 * R3R (第 653 轮, 需求3): click handling for the "排程" details tab.
 *
 * Every segment contributes 4 fixed rows: header, own, assigned, borrowed. Clicking
 * one of the three schedule rows opens that schedule's editor window (owned ->
 * first shared vehicle's order window, ownerless -> the R3R loose schedule editor).
 * Coordinates mirror DrawR3RTrainDetailsScheduleTab() exactly.
 */
bool R3RTrainDetailsScheduleRowClick(VehicleID veh_id, Rect r, int line_height, int vscroll_pos, uint16_t vscroll_cap, Point pt)
{
	const Vehicle *const vv = Vehicle::GetIfValid(veh_id);
	if (vv == nullptr || vv->type != VehicleType::Train) return false;
	if (line_height <= 0 || pt.y < r.top || pt.y > r.bottom) return false;
	const int click_row = (pt.y - r.top) / line_height;
	if (click_row < 0 || click_row >= static_cast<int>(vscroll_cap)) return false;
	const int line_index = vscroll_pos + click_row;
	if (line_index < 0) return false;

	const std::vector<R3RSegmentScheduleInfo> segs = R3RGetChainSegmentSchedules(vv);
	const size_t seg_index = static_cast<size_t>(line_index) / 4;
	const int kind = line_index % 4;
	if (seg_index >= segs.size() || kind == 0) return false;

	const OrderList *ol = nullptr;
	switch (kind) {
		case 1: ol = segs[seg_index].own; break;
		case 2: ol = segs[seg_index].assigned; break;
		case 3: ol = segs[seg_index].borrowed; break;
		default: break;
	}
	if (ol == nullptr) return false;
	R3RShowScheduleEditorFor(ol);
	return true;
}

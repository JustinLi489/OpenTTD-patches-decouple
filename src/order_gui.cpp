/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file order_gui.cpp GUI related to orders. */

#include "stdafx.h"
#include "command_func.h"
#include "viewport_func.h"
#include "depot_map.h"
#include "train.h"

#include "roadveh.h"
#include "timetable.h"
#include "strings_func.h"
#include "company_func.h"
#include "dropdown_type.h"
#include "dropdown_func.h"
#include "textbuf_gui.h"
#include "string_func.h"
#include "tilehighlight_func.h"
#include "network/network.h"
#include "station_base.h"
#include "industry.h"
#include "waypoint_base.h"
#include "core/geometry_func.hpp"
#include "infrastructure_func.h"
#include "hotkeys.h"
#include "aircraft.h"
#include "date_func.h"
#include "engine_func.h"
#include "vehicle_func.h"
#include "vehiclelist.h"
#include "error.h"
#include "tracerestrict.h"
#include "tracerestrict_cmd.h"
#include "couple_group.h"
#include "scope.h"
#include "zoom_func.h"
#include "order_cmd.h"
#include "r3r_schedule_gui.h"
#include "train_cmd.h"
#include "group_cmd.h"
#include "core/backup_type.hpp"
#include "core/string_consumer.hpp"
#include "fios.h"
#include "time_type.h"

#include "widgets/order_widget.h"

#include "table/strings.h"

#include "safeguards.h"

extern Owner R3RGetChainControlOwner(const Vehicle *v);

/**
 * R3R (第 656 轮, 五层排程模型): 这辆车此刻「正执行排程」的来源层是分配得还是自有?
 *
 * 按 GetEffectiveOrders() 的同一优先级解析，不做指针相等猜测：
 *  1) 仍在耦合借用 (r3r_follow_orders 非空且非旧池层): 借用得 = 控制段正执行，
 *     于是来源层跟随控制段——控制段有分配得则为分配得，否则为自有；
 *  2) 旧调度池层 (r3r_follow_pool): 历史上属于分配得层，视为分配得；
 *  3) 未借用: 本段 r3r_assigned_orders 非空即分配得层，否则自有层。
 *
 * @param v 要查询的列车车节（任意一节即可，非列车返回 false）。
 * @return true = 正执行排程来自「分配得排程」层；false = 来自「自有排程」层。
 */
static bool R3RScheduleDrivenIsAssigned(const Vehicle *v)
{
	if (v == nullptr || v->type != VehicleType::Train) return false;
	const Train *const t = Train::From(v);
	if (t->r3r_follow_orders != nullptr) {
		if (t->r3r_follow_pool) return true;
		const Train *const control = R3RGetChainControlSegmentOf(t);
		if (control != nullptr && control != t) return control->r3r_assigned_orders != nullptr;
		return t->r3r_assigned_orders != nullptr;
	}
	return t->r3r_assigned_orders != nullptr;
}

enum CargoTypeOrdersWindowVariant {
	CTOWV_LOAD   = 0,
	CTOWV_UNLOAD = 1,
};

/** Cargo type orders strings for load dropdowns. */
static const StringID _cargo_type_load_order_dropdown[] = {
	STR_ORDER_DROP_LOAD_IF_POSSIBLE,      // OrderLoadType::LoadIfPossible
	STR_EMPTY,
	STR_CARGO_TYPE_ORDERS_DROP_FULL_LOAD, // OrderLoadType::FullLoad
	STR_EMPTY,
	STR_ORDER_DROP_NO_LOADING,            // OrderLoadType::NoLoad
};
static const uint32_t _cargo_type_load_order_dropdown_hidden_mask = 0xA; // 01010

/** Cargo type orders strings for unload dropdowns. */
static const StringID _cargo_type_unload_order_dropdown[] = {
	STR_ORDER_DROP_UNLOAD_IF_ACCEPTED, // OrderUnloadType::UnloadIfPossible
	STR_ORDER_DROP_UNLOAD,             // OrderUnloadType::Unload
	STR_ORDER_DROP_TRANSFER,           // OrderUnloadType::Transfer
	STR_EMPTY,
	STR_ORDER_DROP_NO_UNLOADING,       // OrderUnloadType::NoUnload
};
static const uint32_t _cargo_type_unload_order_dropdown_hidden_mask = 0x8; // 01000

DropDownList GetSlotDropDownList(Owner owner, TraceRestrictSlotID slot_id, int &selected, VehicleType vehtype, bool show_other_types);
DropDownList GetSlotGroupDropDownList(Owner owner, TraceRestrictSlotGroupID slot_group_id, int &selected, VehicleType vehtype);
DropDownList GetCounterDropDownList(Owner owner, TraceRestrictCounterID ctr_id, int &selected);

StringID GetSlotGroupWarning(TraceRestrictSlotGroupID slot_group, Owner owner);

static bool ModifyOrder(const Vehicle *v, VehicleOrderID order_id, ModifyOrderFlags mof, uint16_t data, bool error_msg = true)
{
	return Command<Commands::ModifyOrder>::Post(error_msg ? STR_ERROR_CAN_T_MODIFY_THIS_ORDER : (StringID)0, v->tile, v->index, order_id, mof, data, {}, {});
}

/**
 * R3R: Count the coupled-on segments of a train. A segment is a powered chain
 * coupled onto the train whose front carries the SegmentFront marker; the
 * train's own front is not a segment. Used to build the decouple-boundary
 * choices for a #OT_DECOUPLE order.
 * @param v The order window's vehicle (any type; only trains have segments).
 * @return Number of coupled-on segments.
 */
static uint CountCoupleSegments(const Vehicle *v)
{
	if (v == nullptr || v->type != VehicleType::Train) return 0;
	uint count = 0;
	for (const Train *t = Train::From(v)->First()->GetNextVehicle(); t != nullptr; t = t->GetNextVehicle()) {
		if (t->IsSegmentFront()) count++;
	}
	return count;
}

struct CargoTypeOrdersWindow : public Window {
private:
	CargoTypeOrdersWindowVariant variant;

	const Vehicle *vehicle = nullptr;               ///< Vehicle owning the orders being displayed and manipulated.
	VehicleOrderID order_id = INVALID_VEH_ORDER_ID; ///< Index of the order concerned by this window.

	VehicleOrderID order_count = 0;                 ///< Count of the orders of the vehicle owning this window
	const Order *order = nullptr;                   ///< Order pointer at construction time;

	static const uint8_t CARGO_ICON_WIDTH  = 12;
	static const uint8_t CARGO_ICON_HEIGHT =  8;

	std::span<const StringID> cargo_type_order_dropdown{}; ///< Strings used to populate order dropdowns.
	uint32_t cargo_type_order_dropdown_hmask = 0;          ///< Hidden mask for order dropdowns.

	uint max_cargo_name_width = 0;     ///< Greatest width of cargo names.
	uint max_cargo_dropdown_width = 0; ///< Greatest width of order names.

	uint set_to_all_dropdown_sel = 0;  ///< Selected entry for the 'set to all' dropdown

	/**
	 * Initialize \c max_cargo_name_width and \c max_cargo_dropdown_width.
	 * @post \c max_cargo_name_width
	 * @post \c max_cargo_dropdown_width
	 */
	void InitMaxWidgetWidth()
	{
		this->max_cargo_name_width = 0;
		for (int i = 0; i < (int)_sorted_standard_cargo_specs.size(); i++) {
			this->max_cargo_name_width = std::max(this->max_cargo_name_width, GetStringBoundingBox(GetString(_sorted_cargo_specs[i]->name)).width);
		}
		this->max_cargo_dropdown_width = 0;
		for (StringID str : this->cargo_type_order_dropdown) {
			this->max_cargo_dropdown_width = std::max(this->max_cargo_dropdown_width, GetStringBoundingBox(GetString(str)).width);
		}
	}

	/** Populate the selected entry of order dropdowns. */
	void InitDropdownSelectedTypes()
	{
		StringID tooltip = STR_CARGO_TYPE_LOAD_ORDERS_DROP_TOOLTIP + this->variant;
		const Order *order = this->GetOrder(this->order_id);
		for (int i = 0; i < (int)_sorted_standard_cargo_specs.size(); i++) {
			const CargoSpec *cs = _sorted_cargo_specs[i];
			const CargoType cargo_id = cs->Index();
			uint8_t order_type = (this->variant == CTOWV_LOAD) ? (uint8_t) order->GetCargoLoadTypeRaw(cargo_id) : (uint8_t) order->GetCargoUnloadTypeRaw(cargo_id);
			this->GetWidget<NWidgetCore>(WID_CTO_CARGO_DROPDOWN_FIRST + i)->SetStringTip(this->cargo_type_order_dropdown[order_type], tooltip);
		}
		this->GetWidget<NWidgetCore>(WID_CTO_SET_TO_ALL_DROPDOWN)->SetString(this->cargo_type_order_dropdown[this->set_to_all_dropdown_sel]);
	}

	/**
	 * Returns the load/unload type of this order for the specified cargo.
	 * @param cargo_id The cargo index for which we want the load/unload type.
	 * @return an OrderLoadType if \c load_variant = true, an OrderUnloadType otherwise.
	 */
	uint8_t GetOrderActionTypeForCargo(CargoType cargo_id)
	{
		const Order *order = this->GetOrder(this->order_id);
		return (this->variant == CTOWV_LOAD) ? to_underlying(order->GetCargoLoadTypeRaw(cargo_id)) : to_underlying(order->GetCargoUnloadTypeRaw(cargo_id));
	}

	/** R3R: this window is always bound to a vehicle, so this is just the vehicle's order count. */
	VehicleOrderID GetNumOrdersOfHost() const { return this->vehicle->GetNumOrders(); }
	/** R3R: this window is always bound to a vehicle. */
	const Order *GetOrder(VehicleOrderID index) const { return this->vehicle->GetOrder(index); }

	bool CheckOrderStillValid() const
	{
		if (this->GetNumOrdersOfHost() != this->order_count) return false;
		if (this->GetOrder(this->order_id) != this->order) return false;
		return true;
	}

public:
	/**
	 * Instantiate a new CargoTypeOrdersWindow.
	 * @param desc The window description.
	 * @param v The vehicle the order belongs to.
	 * @param order_id Which order to display/edit.
	 * @param variant Which aspect of the order to display/edit: load or unload.
	 * @pre \c v != nullptr
	 */
	CargoTypeOrdersWindow(WindowDesc &desc, const Vehicle *v, VehicleOrderID order_id, CargoTypeOrdersWindowVariant variant) : Window(desc)
	{
		this->variant = variant;
		this->cargo_type_order_dropdown = (this->variant == CTOWV_LOAD) ? _cargo_type_load_order_dropdown : _cargo_type_unload_order_dropdown;
		this->cargo_type_order_dropdown_hmask = (this->variant == CTOWV_LOAD) ? _cargo_type_load_order_dropdown_hidden_mask : _cargo_type_unload_order_dropdown_hidden_mask;
		this->InitMaxWidgetWidth();

		this->vehicle = v;
		this->order_id = order_id;
		this->order_count = v->GetNumOrders();
		this->order = v->GetOrder(order_id);
		this->set_to_all_dropdown_sel = 0;

		this->CreateNestedTree();
		this->GetWidget<NWidgetCore>(WID_CTO_HEADER)->SetStringTip(STR_CARGO_TYPE_ORDERS_LOAD_TITLE + this->variant, STR_NULL);
		this->GetWidget<NWidgetStacked>(WID_CTO_SELECT)->SetDisplayedPlane((_sorted_standard_cargo_specs.size() >= 32) ? 0 : SZSP_NONE);
		this->InitDropdownSelectedTypes();
		this->FinishInitNested(v->index);

		this->owner = v->owner;
	}

	void Close(int data = 0) override
	{
		FocusWindowById(WindowClass::VehicleOrders, this->window_number);
		this->Window::Close();
	}

	virtual void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, Dimension &fill, Dimension &resize) override
	{
		if (widget == WID_CTO_HEADER) {
			size.height = std::max(size.height, (uint) GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.framerect.Vertical());
		} else if (WID_CTO_CARGO_LABEL_FIRST <= widget && widget <= WID_CTO_CARGO_LABEL_LAST) {
			size.width  = std::max(size.width, WidgetDimensions::scaled.framerect.left + this->CARGO_ICON_WIDTH + WidgetDimensions::scaled.framerect.Horizontal() + this->max_cargo_name_width + padding.width);
			size.height = std::max(size.height, (uint) GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.framerect.Vertical());
		} else if ((WID_CTO_CARGO_DROPDOWN_FIRST <= widget && widget <= WID_CTO_CARGO_DROPDOWN_LAST) || widget == WID_CTO_SET_TO_ALL_DROPDOWN) {
			size.width  = std::max(size.width, WidgetDimensions::scaled.dropdowntext.Horizontal() + this->max_cargo_dropdown_width + NWidgetLeaf::GetDropdownBoxDimension().width);
			size.height = std::max(size.height, (uint) WidgetDimensions::scaled.dropdowntext.Vertical() + GetCharacterHeight(FontSize::Normal));
		} else if (widget == WID_CTO_SET_TO_ALL_LABEL) {
			size.width = std::max(size.width, this->max_cargo_name_width + WidgetDimensions::scaled.framerect.right + padding.width);
			size.height = std::max(size.height, (uint) GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.framerect.Vertical());
		}
	}

	virtual void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (WID_CTO_CARGO_LABEL_FIRST <= widget && widget <= WID_CTO_CARGO_LABEL_LAST) {
			Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
			const CargoSpec *cs = _sorted_cargo_specs[widget - WID_CTO_CARGO_LABEL_FIRST];
			bool rtl = (_current_text_dir == TD_RTL);

			/* Draw cargo icon. */
			int rect_left   = rtl ? ir.right - this->CARGO_ICON_WIDTH : ir.left;
			int rect_right  = rect_left + this->CARGO_ICON_WIDTH;
			int rect_top    = ir.top + ((ir.bottom - ir.top) - this->CARGO_ICON_HEIGHT) / 2;
			int rect_bottom = rect_top + this->CARGO_ICON_HEIGHT;
			GfxFillRect(rect_left, rect_top, rect_right, rect_bottom, PC_BLACK);
			GfxFillRect(rect_left + 1, rect_top + 1, rect_right - 1, rect_bottom - 1, cs->legend_colour);

			/* Draw cargo name */
			int text_left  = rtl ? ir.left : rect_right + WidgetDimensions::scaled.framerect.left;
			int text_right = rtl ? rect_left - WidgetDimensions::scaled.framerect.left : ir.right;
			int text_top   = ir.top;
			DrawString(text_left, text_right, text_top, GetString(cs->name), TextColour::Black);
		}
	}

	virtual void OnClick(Point pt, WidgetID widget, int click_count) override
	{
		if (!this->CheckOrderStillValid()) {
			this->Close();
			return;
		}
		if (widget == WID_CTO_CLOSEBTN) {
			this->Close();
		} else if (WID_CTO_CARGO_DROPDOWN_FIRST <= widget && widget <= WID_CTO_CARGO_DROPDOWN_LAST) {
			const CargoSpec *cs = _sorted_cargo_specs[widget - WID_CTO_CARGO_DROPDOWN_FIRST];
			const CargoType cargo_id = cs->Index();

			ShowDropDownMenu(this, this->cargo_type_order_dropdown, this->GetOrderActionTypeForCargo(cargo_id), widget, 0, this->cargo_type_order_dropdown_hmask);
		} else if (widget == WID_CTO_SET_TO_ALL_DROPDOWN) {
			ShowDropDownMenu(this, this->cargo_type_order_dropdown, this->set_to_all_dropdown_sel, widget, 0, this->cargo_type_order_dropdown_hmask);
		}
	}

	virtual void OnDropdownSelect(WidgetID widget, int action_type, int) override
	{
		if (!this->CheckOrderStillValid()) {
			this->Close();
			return;
		}
		ModifyOrderFlags mof = (this->variant == CTOWV_LOAD) ? MOF_CARGO_TYPE_LOAD : MOF_CARGO_TYPE_UNLOAD;
		if (WID_CTO_CARGO_DROPDOWN_FIRST <= widget && widget <= WID_CTO_CARGO_DROPDOWN_LAST) {
			const CargoSpec *cs = _sorted_cargo_specs[widget - WID_CTO_CARGO_DROPDOWN_FIRST];
			const CargoType cargo_id = cs->Index();
			uint8_t order_action_type = this->GetOrderActionTypeForCargo(cargo_id);

			if (action_type == order_action_type) return;

			Command<Commands::ModifyOrder>::Post(STR_ERROR_CAN_T_MODIFY_THIS_ORDER, this->vehicle->tile, this->vehicle->index, this->order_id, mof, action_type, cargo_id, {});

			this->GetWidget<NWidgetCore>(widget)->SetStringTip(this->cargo_type_order_dropdown[this->GetOrderActionTypeForCargo(cargo_id)], STR_CARGO_TYPE_LOAD_ORDERS_DROP_TOOLTIP + this->variant);
			this->SetWidgetDirty(widget);
		} else if (widget == WID_CTO_SET_TO_ALL_DROPDOWN) {
			Command<Commands::ModifyOrder>::Post(STR_ERROR_CAN_T_MODIFY_THIS_ORDER, this->vehicle->tile, this->vehicle->index, this->order_id, mof, action_type, INVALID_CARGO, {});

			for (int i = 0; i < (int)_sorted_standard_cargo_specs.size(); i++) {
				const CargoSpec *cs = _sorted_cargo_specs[i];
				const CargoType cargo_id = cs->Index();
				if (action_type != this->GetOrderActionTypeForCargo(cargo_id)) {
					this->GetWidget<NWidgetCore>(i + WID_CTO_CARGO_DROPDOWN_FIRST)->SetStringTip(this->cargo_type_order_dropdown[this->GetOrderActionTypeForCargo(cargo_id)], STR_CARGO_TYPE_LOAD_ORDERS_DROP_TOOLTIP + this->variant);
					this->SetWidgetDirty(i + WID_CTO_CARGO_DROPDOWN_FIRST);
				}
			}

			if (action_type != (int) this->set_to_all_dropdown_sel) {
				this->set_to_all_dropdown_sel = action_type;
				this->GetWidget<NWidgetCore>(widget)->SetString(this->cargo_type_order_dropdown[this->set_to_all_dropdown_sel]);
				this->SetWidgetDirty(widget);
			}
		}
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (!this->CheckOrderStillValid()) {
			return {};
		}
		if (widget == WID_CTO_CAPTION) {
			return GetString(STR_CARGO_TYPE_ORDERS_LOAD_CAPTION + this->variant,
					this->vehicle->index, this->order_id + 1, this->GetOrder(this->order_id)->GetDestination());
		}
		return this->Window::GetWidgetString(widget, stringid);
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	virtual void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!this->CheckOrderStillValid()) {
			this->Close();
			return;
		}
		if (gui_scope) {
			this->InitDropdownSelectedTypes();
			this->SetDirty();
		}
	}
};

/**
 * Make a list of panel for each available cargo type.
 * Each panel contains a label to display the cargo name.
 * @return A vertical container of cargo type orders rows.
 * @post \c *biggest_index contains the largest used index in the tree.
 */
static std::unique_ptr<NWidgetBase> MakeCargoTypeOrdersRows(bool right)
{
	std::unique_ptr<NWidgetVertical> ver = std::make_unique<NWidgetVertical>();

	const bool dual_column = (_sorted_standard_cargo_specs.size() >= 32);
	if (right && !dual_column) return ver;

	const uint second_column_start = static_cast<uint>(dual_column ? (_sorted_standard_cargo_specs.size() + 1) / 2 : _sorted_standard_cargo_specs.size());
	const uint start = (right ? second_column_start : 0);
	const uint end = (right ? static_cast<uint>(_sorted_standard_cargo_specs.size()) : second_column_start);

	for (uint i = start; i < end; i++) {
		/* Cargo row */
		std::unique_ptr<NWidgetBackground> panel = std::make_unique<NWidgetBackground>(WWT_PANEL, Colours::Grey, WID_CTO_CARGO_ROW_FIRST + i);
		std::unique_ptr<NWidgetHorizontal> horiz = std::make_unique<NWidgetHorizontal>();

		/* Cargo label */
		std::unique_ptr<NWidgetBackground> label = std::make_unique<NWidgetBackground>(WWT_PANEL, Colours::Grey, WID_CTO_CARGO_LABEL_FIRST + i);
		label->SetFill(1, 0);
		label->SetResize(1, 0);
		horiz->Add(std::move(label));

		/* Orders dropdown */
		std::unique_ptr<NWidgetLeaf> dropdown = std::make_unique<NWidgetLeaf>(WWT_DROPDOWN, Colours::Grey, WID_CTO_CARGO_DROPDOWN_FIRST + i, WidgetData{}, STR_EMPTY);
		dropdown->SetFill(1, 0);
		dropdown->SetResize(1, 0);
		horiz->Add(std::move(dropdown));

		panel->Add(std::move(horiz));
		ver->Add(std::move(panel));
	}

	return ver;
}

static std::unique_ptr<NWidgetBase> MakeCargoTypeOrdersRowsLeft()
{
	return MakeCargoTypeOrdersRows(false);
}

static std::unique_ptr<NWidgetBase> MakeCargoTypeOrdersRowsRight()
{
	return MakeCargoTypeOrdersRows(true);
}

/** Widgets definition of CargoTypeOrdersWindow. */
static constexpr NWidgetPart _nested_cargo_type_orders_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_CTO_CAPTION), SetToolTip(STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(WWT_LABEL, Colours::Invalid, WID_CTO_HEADER), SetFill(1, 0), SetResize(1, 0), SetToolTip(STR_NULL),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(NWID_HORIZONTAL),
			NWidgetFunction(MakeCargoTypeOrdersRowsLeft),
			NWidget(NWID_SELECTION, Colours::Grey, WID_CTO_SELECT),
				NWidgetFunction(MakeCargoTypeOrdersRowsRight),
			EndContainer(),
		EndContainer(),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(1, 4), SetFill(1, 0), SetResize(1, 0), EndContainer(), // SPACER
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey),
			NWidget(WWT_TEXT, Colours::Invalid, WID_CTO_SET_TO_ALL_LABEL), SetPadding(0, 0, 0, 12 + WidgetDimensions::unscaled.framerect.Horizontal()), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_CARGO_TYPE_ORDERS_SET_TO_ALL_LABEL, STR_CARGO_TYPE_ORDERS_SET_TO_ALL_TOOLTIP),
		EndContainer(),
		NWidget(WWT_DROPDOWN, Colours::Grey, WID_CTO_SET_TO_ALL_DROPDOWN), SetFill(1, 0), SetResize(1, 0), SetToolTip(STR_CARGO_TYPE_ORDERS_SET_TO_ALL_TOOLTIP),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_CTO_CLOSEBTN), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_CARGO_TYPE_ORDERS_CLOSE_BUTTON, STR_TOOLTIP_CLOSE_WINDOW),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

/** Window description for the 'load' variant of CargoTypeOrdersWindow. */
static WindowDesc _cargo_type_load_orders_widgets (__FILE__, __LINE__,
	WindowPosition::Automatic, nullptr, 195, 186,
	WindowClass::VehicleCargoTypeLoadOrders, WindowClass::VehicleOrders,
	WindowDefaultFlag::Construction,
	_nested_cargo_type_orders_widgets
);

/** Window description for the 'unload' variant of CargoTypeOrdersWindow. */
static WindowDesc _cargo_type_unload_orders_widgets (__FILE__, __LINE__,
	WindowPosition::Automatic, nullptr, 195, 186,
	WindowClass::VehicleCargoTypeUnloadOrders, WindowClass::VehicleOrders,
	WindowDefaultFlag::Construction,
	_nested_cargo_type_orders_widgets
);

/**
 * Show the CargoTypeOrdersWindow for an order.
 * @param v The vehicle the order belongs to.
 * @param parent The parent window.
 * @param order_id Which order to display/edit.
 * @param variant Which aspect of the order to display/edit: load or unload.
 * @pre \c v != nullptr
 */
void ShowCargoTypeOrdersWindow(const Vehicle *v, Window *parent, VehicleOrderID order_id, CargoTypeOrdersWindowVariant variant)
{
	WindowDesc &desc = (variant == CTOWV_LOAD) ? _cargo_type_load_orders_widgets : _cargo_type_unload_orders_widgets;
	CloseWindowById(desc.cls, v->index);
	CargoTypeOrdersWindow *w = new CargoTypeOrdersWindow(desc, v, order_id, variant);
	w->parent = parent;
}


/** Order load types that could be given to station orders. */
static const StringID _station_load_types[][8][8] = {
	{
		/* No refitting. */
		{
			INVALID_STRING_ID,
			INVALID_STRING_ID,
			STR_ORDER_FULL_LOAD,
			STR_ORDER_FULL_LOAD_ANY,
			STR_ORDER_NO_LOAD,
			INVALID_STRING_ID,
			STR_ORDER_CARGO_TYPE_LOAD,
			INVALID_STRING_ID,
		}, {
			STR_ORDER_UNLOAD,
			INVALID_STRING_ID,
			STR_ORDER_UNLOAD_FULL_LOAD,
			STR_ORDER_UNLOAD_FULL_LOAD_ANY,
			STR_ORDER_UNLOAD_NO_LOAD,
			INVALID_STRING_ID,
			STR_ORDER_UNLOAD_CARGO_TYPE_LOAD,
			INVALID_STRING_ID,
		}, {
			STR_ORDER_TRANSFER,
			INVALID_STRING_ID,
			STR_ORDER_TRANSFER_FULL_LOAD,
			STR_ORDER_TRANSFER_FULL_LOAD_ANY,
			STR_ORDER_TRANSFER_NO_LOAD,
			INVALID_STRING_ID,
			STR_ORDER_TRANSFER_CARGO_TYPE_LOAD,
			INVALID_STRING_ID,
		}, {
			/* Unload and transfer do not work together. */
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
		}, {
			STR_ORDER_NO_UNLOAD,
			INVALID_STRING_ID,
			STR_ORDER_NO_UNLOAD_FULL_LOAD,
			STR_ORDER_NO_UNLOAD_FULL_LOAD_ANY,
			STR_ORDER_NO_UNLOAD_NO_LOAD,
			INVALID_STRING_ID,
			STR_ORDER_NO_UNLOAD_CARGO_TYPE_LOAD,
			INVALID_STRING_ID,
		}, {
			STR_ORDER_CARGO_TYPE_UNLOAD,
			INVALID_STRING_ID,
			STR_ORDER_CARGO_TYPE_UNLOAD_FULL_LOAD,
			STR_ORDER_CARGO_TYPE_UNLOAD_FULL_LOAD_ANY,
			STR_ORDER_CARGO_TYPE_UNLOAD_NO_LOAD,
			INVALID_STRING_ID,
			STR_ORDER_CARGO_TYPE_UNLOAD_CARGO_TYPE_LOAD,
			INVALID_STRING_ID,
		}, {
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
		}, {
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
		}
	}, {
		/* With auto-refitting. No loading and auto-refitting do not work together. */
		{
			STR_ORDER_AUTO_REFIT,
			INVALID_STRING_ID,
			STR_ORDER_FULL_LOAD_REFIT,
			STR_ORDER_FULL_LOAD_ANY_REFIT,
			INVALID_STRING_ID,
			INVALID_STRING_ID,
			STR_ORDER_CARGO_TYPE_LOAD_REFIT,
			INVALID_STRING_ID,
		}, {
			STR_ORDER_UNLOAD_REFIT,
			INVALID_STRING_ID,
			STR_ORDER_UNLOAD_FULL_LOAD_REFIT,
			STR_ORDER_UNLOAD_FULL_LOAD_ANY_REFIT,
			INVALID_STRING_ID,
			INVALID_STRING_ID,
			STR_ORDER_UNLOAD_CARGO_TYPE_LOAD_REFIT,
			INVALID_STRING_ID,
		}, {
			STR_ORDER_TRANSFER_REFIT,
			INVALID_STRING_ID,
			STR_ORDER_TRANSFER_FULL_LOAD_REFIT,
			STR_ORDER_TRANSFER_FULL_LOAD_ANY_REFIT,
			INVALID_STRING_ID,
			INVALID_STRING_ID,
			STR_ORDER_TRANSFER_CARGO_TYPE_LOAD_REFIT,
			INVALID_STRING_ID,
		}, {
			/* Unload and transfer do not work together. */
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
		}, {
			STR_ORDER_NO_UNLOAD_REFIT,
			INVALID_STRING_ID,
			STR_ORDER_NO_UNLOAD_FULL_LOAD_REFIT,
			STR_ORDER_NO_UNLOAD_FULL_LOAD_ANY_REFIT,
			INVALID_STRING_ID,
			INVALID_STRING_ID,
			STR_ORDER_NO_UNLOAD_CARGO_TYPE_LOAD_REFIT,
			INVALID_STRING_ID,
		}, {
			STR_ORDER_CARGO_TYPE_UNLOAD_REFIT,
			INVALID_STRING_ID,
			STR_ORDER_CARGO_TYPE_UNLOAD_FULL_LOAD_REFIT,
			STR_ORDER_CARGO_TYPE_UNLOAD_FULL_LOAD_ANY_REFIT,
			INVALID_STRING_ID,
			INVALID_STRING_ID,
			STR_ORDER_CARGO_TYPE_UNLOAD_CARGO_TYPE_LOAD_REFIT,
			INVALID_STRING_ID,
		}, {
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
		}, {
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
			INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID, INVALID_STRING_ID,
		}
	}
};

static const StringID _order_non_stop_dropdown[] = {
	STR_ORDER_GO_TO,
	STR_ORDER_GO_NON_STOP_TO,
	STR_ORDER_GO_VIA,
	STR_ORDER_GO_NON_STOP_VIA,
};

static const StringID _order_full_load_dropdown[] = {
	STR_ORDER_DROP_LOAD_IF_POSSIBLE,
	STR_EMPTY,
	STR_ORDER_DROP_FULL_LOAD_ALL,
	STR_ORDER_DROP_FULL_LOAD_ANY,
	STR_ORDER_DROP_NO_LOADING,
	STR_EMPTY,
	STR_ORDER_DROP_CARGO_TYPE_LOAD,
};

static const StringID _order_unload_dropdown[] = {
	STR_ORDER_DROP_UNLOAD_IF_ACCEPTED,
	STR_ORDER_DROP_UNLOAD,
	STR_ORDER_DROP_TRANSFER,
	STR_EMPTY,
	STR_ORDER_DROP_NO_UNLOADING,
	STR_ORDER_DROP_CARGO_TYPE_UNLOAD,
};

enum OrderDropDownID {
	ODDI_GO_TO,
	ODDI_GO_TO_NEAREST_DEPOT,
	ODDI_CONDITIONAL,
	ODDI_SHARE,
	ODDI_INSERT_FROM_VEHICLE,
	ODDI_TRY_ACQUIRE_SLOT,
	ODDI_RELEASE_SLOT,
	ODDI_RELEASE_SLOT_GROUP,
	ODDI_CHANGE_COUNTER,
	ODDI_LABEL_TEXT,
	ODDI_LABEL_DEPARTURES_VIA,
	ODDI_DECOUPLE,
	ODDI_GOTO_COUPLE,
	ODDI_WAIT_COUPLE,
};

static const StringID _order_manage_list_dropdown[] = {
	STR_ORDER_REVERSE_ORDER_LIST,
	STR_ORDER_APPEND_REVERSED_ORDER_LIST,
	STR_ORDER_EXPORT_ORDER_LIST,
	STR_ORDER_IMPORT_ORDER_LIST_REPLACE,
	STR_ORDER_IMPORT_ORDER_LIST_APPEND,
	STR_ORDER_IMPORT_ORDER_LIST_APPEND_REVERSED
};

/** Variables for conditional orders; this defines the order of appearance in the dropdown box */
static const OrderConditionVariable _order_conditional_variable[] = {
	OrderConditionVariable::LoadPercentage,
	OrderConditionVariable::CargoLoadPercentage,
	OrderConditionVariable::Reliability,
	OrderConditionVariable::MaxReliability,
	OrderConditionVariable::MaxSpeed,
	OrderConditionVariable::Age,
	OrderConditionVariable::RemainingLifetime,
	OrderConditionVariable::RequiresService,
	OrderConditionVariable::CargoWaiting,
	OrderConditionVariable::CargoWaitingAmount,
	OrderConditionVariable::CargoWaitingAmountPercentage,
	OrderConditionVariable::CargoAcceptance,
	OrderConditionVariable::FreePlatforms,
	OrderConditionVariable::SlotOccupancy,
	OrderConditionVariable::VehicleInSlot,
	OrderConditionVariable::VehicleInSlotGroup,
	OrderConditionVariable::CounterValue,
	OrderConditionVariable::TimeDate,
	OrderConditionVariable::Timetable,
	OrderConditionVariable::DispatchSlot,
	OrderConditionVariable::Percent,
	OrderConditionVariable::DrivingBackwards,
	OrderConditionVariable::Unconditionally,
};

static const StringID _order_conditional_condition[] = {
	STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS,
	STR_ORDER_CONDITIONAL_COMPARATOR_NOT_EQUALS,
	STR_ORDER_CONDITIONAL_COMPARATOR_LESS_THAN,
	STR_ORDER_CONDITIONAL_COMPARATOR_LESS_EQUALS,
	STR_ORDER_CONDITIONAL_COMPARATOR_MORE_THAN,
	STR_ORDER_CONDITIONAL_COMPARATOR_MORE_EQUALS,
	STR_ORDER_CONDITIONAL_COMPARATOR_IS_TRUE,
	STR_ORDER_CONDITIONAL_COMPARATOR_IS_FALSE,
};

static const StringID _order_conditional_condition_has[] = {
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS_NO,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS_LESS_THAN,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS_LESS_EQUALS,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS_MORE_THAN,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS_MORE_EQUALS,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS,
	STR_ORDER_CONDITIONAL_COMPARATOR_HAS_NO,
};

static const StringID _order_conditional_condition_accepts[] = {
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_ACCEPTS,
	STR_ORDER_CONDITIONAL_COMPARATOR_DOES_NOT_ACCEPT,
};

static const StringID _order_conditional_condition_occupancy[] = {
	STR_ORDER_CONDITIONAL_COMPARATOR_OCCUPANCY_EMPTY,
	STR_ORDER_CONDITIONAL_COMPARATOR_OCCUPANCY_NOT_EMPTY,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_FULLY_OCCUPIED,
	STR_ORDER_CONDITIONAL_COMPARATOR_NOT_YET_FULLY_OCCUPIED,
};

static const StringID _order_conditional_condition_is_in_slot[] = {
	STR_ORDER_CONDITIONAL_COMPARATOR_TRAIN_IN_ACQUIRE_SLOT,
	STR_ORDER_CONDITIONAL_COMPARATOR_TRAIN_NOT_IN_ACQUIRE_SLOT,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_TRAIN_IN_SLOT,
	STR_ORDER_CONDITIONAL_COMPARATOR_TRAIN_NOT_IN_SLOT,
};

static const StringID _order_conditional_condition_is_in_slot_non_train[] = {
	STR_ORDER_CONDITIONAL_COMPARATOR_VEHICLE_IN_ACQUIRE_SLOT,
	STR_ORDER_CONDITIONAL_COMPARATOR_VEHICLE_NOT_IN_ACQUIRE_SLOT,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_VEHICLE_IN_SLOT,
	STR_ORDER_CONDITIONAL_COMPARATOR_VEHICLE_NOT_IN_SLOT,
};

static const StringID _order_conditional_condition_dispatch_slot_first[] = {
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_FIRST,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_NOT_FIRST,
};

static const StringID _order_conditional_condition_dispatch_slot_last[] = {
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_LAST,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_NOT_LAST,
};

static const StringID _order_conditional_condition_dispatch_slot_tag[] = {
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_HAS_TAG,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_DOESNT_HAVE_TAG,
};

static const StringID _order_conditional_condition_dispatch_slot_route[] = {
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_NULL,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_USES_ROUTE,
	STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_DOESNT_USE_ROUTE,
};

extern uint ConvertSpeedToDisplaySpeed(uint speed, VehicleType type);
extern uint ConvertDisplaySpeedToSpeed(uint speed, VehicleType type);

static const StringID _order_depot_action_dropdown[] = {
	STR_ORDER_DROP_GO_ALWAYS_DEPOT,
	STR_ORDER_DROP_SERVICE_DEPOT,
	STR_ORDER_DROP_HALT_DEPOT,
	STR_ORDER_DROP_UNBUNCH,
	STR_ORDER_DROP_SELL_DEPOT,
};

/**
 * R3R: human readable label of a destination yard.
 * @param st Destination station (may be nullptr / yard may not exist any more).
 * @param yard Yard ID (0 = whole station).
 */
static std::string R3RYardLabel(const Station *st, uint16_t yard)
{
	if (yard == Station::R3R_YARD_NONE || st == nullptr || yard > st->R3RNumYards()) {
		return GetString(STR_ORDER_R3R_YARD_WHOLE);
	}
	const bool shared = st->R3RIsYardShared(yard);
	/* R3R: a yard the player has renamed shows its own name instead of "yard n". */
	const std::string &name = st->R3RGetYardName(yard);
	if (!name.empty()) {
		return shared ? GetString(STR_ORDER_R3R_YARD_CUSTOM_SHARED, name) : GetString(STR_ORDER_R3R_YARD_CUSTOM, name);
	}
	return shared ? GetString(STR_ORDER_R3R_YARD_NAMED_SHARED, yard)
	              : GetString(STR_ORDER_R3R_YARD_NAMED, yard);
}

/**
 * R3R: build the destination-yard drop down for a station order.
 * The list contains "whole station" plus every yard that currently exists at the
 * order's destination station; the item's result value is the yard ID itself.
 * @param order The order being edited (may be nullptr).
 * @param[out] selected Receives the yard ID that should be pre-selected.
 */
static DropDownList R3RYardDropDownList(const Order *order, int &selected)
{
	DropDownList list;
	list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_R3R_YARD_WHOLE), Station::R3R_YARD_NONE, false));

	selected = Station::R3R_YARD_NONE;
	if (order == nullptr || !order->IsType(OT_GOTO_STATION)) return list;

	const uint16_t cur = order->GetR3RYard();
	const Station *st = Station::GetIfValid(order->GetDestination().ToStationID());
	if (st == nullptr) return list;

	for (uint16_t yard = 1; yard <= st->R3RNumYards(); yard++) {
		list.push_back(MakeDropDownListStringItem(R3RYardLabel(st, yard), yard, false));
		if (yard == cur) selected = yard;
	}
	return list;
}

/**
 * R3R: build the couple-side drop down for a GOTO_COUPLE order.
 * The list items carry the #OrderCoupleSide value as their result.
 * @param order The order being edited (may be nullptr).
 * @param[out] selected Receives the side that should be pre-selected.
 */
static DropDownList CoupleSideDropDownList(const Order *order, int &selected)
{
	DropDownList list;
	list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_COUPLE_SIDE_FRONT), OCS_FRONT, false));
	list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_COUPLE_SIDE_REAR), OCS_REAR, false));

	selected = OCS_FRONT;
	if (order != nullptr && order->IsType(OT_GOTO_COUPLE)) selected = static_cast<int>(order->GetCoupleSide());
	return list;
}

/**
 * R3R (KI-170): label of the couple group a GOTO_COUPLE order temporarily joins.
 * A group the order names but which has been deleted since is shown as "none",
 * which is also how the game treats it (see R3RGetTempCoupleGroup()).
 * @param order The order being displayed (may be nullptr).
 */
static std::string CoupleTempGroupLabel(const Order *order)
{
	if (order == nullptr || (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE))) return GetString(STR_ORDER_COUPLE_TEMP_GROUP_NONE);
	const CoupleGroupID group = order->GetCoupleTempGroup();
	const char *name = R3RGetCoupleGroupName(group);
	if (name == nullptr) return GetString(STR_ORDER_COUPLE_TEMP_GROUP_NONE);
	if (*name == '\0') return GetString(STR_ORDER_COUPLE_TEMP_GROUP_NAMED, group.base() + 1);
	return name;
}

/**
 * R3R (第 455 轮, KI-649): does this order name a temporary couple group which still exists?
 *
 * Only used to decide whether the order line carries the group suffix: an order whose group
 * was deleted since is displayed exactly like one which joins none, because that is also how
 * the game treats it (see R3RGetTempCoupleGroup()).
 * @param order The order being displayed (may be nullptr).
 */
static bool R3RHasTemporaryCoupleGroup(const Order *order)
{
	if (order == nullptr || (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE))) return false;
	return order->HasCoupleTempGroup() && R3RGetCoupleGroupName(order->GetCoupleTempGroup()) != nullptr;
}

/**
 * R3R (KI-170): build the couple-group drop down for a GOTO_COUPLE order.
 * R3R (KI-225): also used for a WAIT_COUPLE order, where the waiting consist
 * declares the group it offers itself to.
 *
 * The list offers "none" plus every couple group the company which owns the
 * order may see (R3RCoupleGroupIsVisibleTo()). The item's result value is the
 * group ID + 1, so that 0 -- the value sent to ModifyOrder for "none" -- stays
 * unambiguous: MOF_COUPLE_TEMP_GROUP decodes it the same way.
 *
 * @param order The order being edited (may be nullptr).
 * @param owner Company which owns the order; decides which groups are listed.
 * @param[out] selected Receives the result value that should be pre-selected.
 */
static DropDownList CoupleTempGroupDropDownList(const Order *order, Owner owner, int &selected)
{
	DropDownList list;
	list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_COUPLE_TEMP_GROUP_NONE), 0, false));

	selected = 0;
	if (order == nullptr || (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE))) return list;

	const CoupleGroupID cur = order->GetCoupleTempGroup();

	/* R3R (第 144 轮 / 需求叁): 挂接分组是一棵树 —— 先按深度优先展开（顶层组在最前，
	 * 子组紧跟在它的父组之后），再用空格缩进把层级画出来。递归用自身做参数的 lambda，
	 * 免得为这一次遍历再加个文件级函数。深度上限防止旧档里的历史环把这里锁死。 */
	std::vector<CoupleGroupID> ordered;
	auto collect = [&](auto &&self, CoupleGroupID parent, uint depth) -> void {
		if (depth > MAX_LENGTH_COUPLE_GROUP_NAME_CHARS) return;
		for (const CoupleGroup *cg : CoupleGroup::Iterate()) {
			if (!R3RCoupleGroupIsVisibleTo(cg, owner) || cg->parent != parent) continue;
			ordered.push_back(cg->index);
			self(self, cg->index, depth + 1);
		}
	};
	collect(collect, INVALID_COUPLE_GROUP, 0);
	/* 兜底：只出现在父子环里的组（深度优先走不到）也要列出来，绝不静默丢组。 */
	for (const CoupleGroup *cg : CoupleGroup::Iterate()) {
		if (!R3RCoupleGroupIsVisibleTo(cg, owner)) continue;
		if (std::find(ordered.begin(), ordered.end(), cg->index) == ordered.end()) ordered.push_back(cg->index);
	}

	for (CoupleGroupID gid : ordered) {
		const CoupleGroup *cg = CoupleGroup::GetIfValid(gid);
		if (cg == nullptr) continue;
		const int value = static_cast<int>(gid.base()) + 1;
		std::string label(static_cast<size_t>(R3RGetCoupleGroupDepth(gid)) * 2, ' ');
		label.append(cg->name);
		list.push_back(MakeDropDownListStringItem(std::move(label), value, false));
		if (gid == cur) selected = value;
	}
	return list;
}

static int DepotActionStringIndex(const Order *order)
{
	if (order->GetDepotActionType() & ODATFB_SELL) {
		return DA_SELL;
	} else if (order->GetDepotActionType() & ODATFB_HALT) {
		return DA_STOP;
	} else if (order->GetDepotActionType() & ODATFB_UNBUNCH) {
		return DA_SERVICE;
	} else if (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service)) {
		return DA_SERVICE;
	} else {
		return DA_ALWAYS_GO;
	}
}

static const StringID _order_refit_action_dropdown[] = {
	STR_ORDER_DROP_REFIT_AUTO,
	STR_ORDER_DROP_REFIT_AUTO_ANY,
};

static const StringID _order_time_date_dropdown[] = {
	STR_TRACE_RESTRICT_TIME_MINUTE,
	STR_TRACE_RESTRICT_TIME_HOUR,
	STR_TRACE_RESTRICT_TIME_HOUR_MINUTE,
	STR_TRACE_RESTRICT_TIME_DAY,
	STR_TRACE_RESTRICT_TIME_MONTH,
};

static const StringID _order_timetable_dropdown[] = {
	STR_TRACE_RESTRICT_TIMETABLE_LATENESS,
	STR_TRACE_RESTRICT_TIMETABLE_EARLINESS,
};

StringID OrderStringForVariable(const Vehicle *v, OrderConditionVariable ocv)
{
	if (ocv > OrderConditionVariable::End) return STR_UNDEFINED;
	/* R3R (KI-604, 第 422 轮): \a v is nullptr when an ownerless schedule is drawn in the
	 * schedule editor. Without a vehicle the two train-only variables are simply named,
	 * they are never narrowed to a vehicle type. */
	if (ocv == OrderConditionVariable::VehicleInSlot && v != nullptr && v->type != VehicleType::Train) return STR_ORDER_CONDITIONAL_VEHICLE_IN_SLOT;
	if (ocv == OrderConditionVariable::VehicleInSlotGroup && v != nullptr && v->type != VehicleType::Train) return STR_ORDER_CONDITIONAL_VEHICLE_IN_SLOT_GROUP;

	static constexpr std::array<StringID, to_underlying(OrderConditionVariable::End)> ocv_names{
		STR_ORDER_CONDITIONAL_LOAD_PERCENTAGE,
		STR_ORDER_CONDITIONAL_RELIABILITY,
		STR_ORDER_CONDITIONAL_MAX_SPEED,
		STR_ORDER_CONDITIONAL_AGE,
		STR_ORDER_CONDITIONAL_REQUIRES_SERVICE,
		STR_ORDER_CONDITIONAL_UNCONDITIONALLY,
		STR_ORDER_CONDITIONAL_REMAINING_LIFETIME,
		STR_ORDER_CONDITIONAL_MAX_RELIABILITY,
		STR_ORDER_CONDITIONAL_CARGO_WAITING,
		STR_ORDER_CONDITIONAL_ACCEPTANCE_DROPDOWN,
		STR_ORDER_CONDITIONAL_FREE_PLATFORMS,
		STR_ORDER_CONDITIONAL_PERCENT,
		STR_ORDER_CONDITIONAL_SLOT_OCCUPANCY,
		STR_ORDER_CONDITIONAL_TRAIN_IN_SLOT,
		STR_ORDER_CONDITIONAL_CARGO_LOAD_PERCENTAGE,
		STR_ORDER_CONDITIONAL_CARGO_WAITING_AMOUNT,
		STR_ORDER_CONDITIONAL_COUNTER_VALUE,
		STR_ORDER_CONDITIONAL_TIME_DATE_VALUE,
		STR_ORDER_CONDITIONAL_TIMETABLE_STATE,
		STR_ORDER_CONDITIONAL_DISPATCH_SLOT,
		STR_ORDER_CONDITIONAL_CARGO_WAITING_AMOUNT_PERCENTAGE,
		STR_ORDER_CONDITIONAL_TRAIN_IN_SLOT_GROUP,
		STR_ORDER_CONDITIONAL_DRIVING_BACKWARDS
	};
	return ocv_names[to_underlying(ocv)];
}

static StringID GetDepotOrderGoToString(const Order &order)
{
	if (order.GetDepotOrderType().Test(OrderDepotTypeFlag::Service)) {
		return (order.GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) ? STR_ORDER_SERVICE_NON_STOP_AT : STR_ORDER_SERVICE_AT;
	} else {
		return (order.GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) ? STR_ORDER_GO_NON_STOP_TO : STR_ORDER_GO_TO;
	}
}

/**
 * R3R (KI-541, 第 376 轮): is the order drawn at \a order_index inside an "air
 * range"?
 *
 * An air range is a span the player wrote between an #OT_GOTO_COUPLE and the
 * #OT_COUPLE_END marker behind it. It is a reference for the driver, never a
 * command: the execution side jumps over it (R3RSkipCoupleAirRanges()) and the
 * order window draws it greyed out and suffixed, which is what tells it apart
 * from the commands the player actually wants to run.
 *
 * The list on screen is the effective one (the driven segment's when control is
 * borrowed), and the markers live in that very list, so no segment row and no
 * hash is involved any more -- the answer cannot go stale.
 */
static bool R3RIsCoupleAirOrderRow(const Vehicle *v, const OrderList *loose_list, int order_index)
{
	if (v != nullptr && v->type != VehicleType::Train) return false;
	const OrderList *const ol = (v != nullptr) ? v->GetEffectiveOrders() : loose_list;
	if (ol == nullptr) return false;
	if (order_index < 0 || order_index > 0xFFFF) return false;
	return R3RIsCoupleAirOrder(ol, (VehicleOrderID)order_index);
}

/** R3R (第 620 轮): is the order drawn at \a order_index inside a "recouple-run" air range? */
static bool R3RIsCoupleRecoupleRunOrderRow(const Vehicle *v, const OrderList *loose_list, int order_index)
{
	if (v != nullptr && v->type != VehicleType::Train) return false;
	const OrderList *const ol = (v != nullptr) ? v->GetEffectiveOrders() : loose_list;
	if (ol == nullptr) return false;
	if (order_index < 0 || order_index > 0xFFFF) return false;
	return R3RIsCoupleRecoupleRunOrder(ol, (VehicleOrderID)order_index);
}

/**
 * Draws an order in order or timetable GUI
 * @param v Vehicle the order belongs to
 * @param order The order to draw
 * @param order_index Index of the order in the orders of the vehicle
 * @param y Y position for drawing
 * @param selected True, if the order is selected
 * @param timetable True, when drawing in the timetable GUI
 * @param left Left border for text drawing
 * @param middle X position between order index and order text
 * @param right Right border for text drawing
 */
/**
 * Draw one line of an order list.
 *
 * R3R (第 421 轮, C-8 / E-2): \a v may be nullptr when the line belongs to an ownerless
 * schedule (see R3RScheduleEditorWindow). No "current order" arrow is drawn in that case,
 * and \a vtype supplies the vehicle type the line is rendered for.
 */
/**
 * R3R (第 424 轮, KI-607 C-5): type-only station usability for an ownerless schedule.
 *
 * CanVehicleUseStation() needs an engine because it also compares the engine subtype
 * with the airport type. An ownerless schedule has neither, and the part which decides
 * "this order can never work" is the facility test, so use exactly that.
 */
static bool R3RCanStationTypeBeUsed(VehicleType vehtype, const Station *st)
{
	switch (vehtype) {
		case VehicleType::Train:    return st->facilities.Test(StationFacility::Train);
		case VehicleType::Road:     return st->facilities.Any({StationFacility::BusStop, StationFacility::TruckStop});
		case VehicleType::Ship:     return st->facilities.Test(StationFacility::Dock);
		case VehicleType::Aircraft: return st->facilities.Test(StationFacility::Airport);
		default:                    return true;
	}
}

void DrawOrderString(const Vehicle *v, const Order *order, int order_index, int y, bool selected, bool timetable, int left, int middle, int right, VehicleType vtype, const OrderList *list, CompanyID owner)
{
	bool rtl = _current_text_dir == TD_RTL;

	const VehicleType vehtype = (v != nullptr) ? v->type : vtype;
	const bool ground_vehicle = (v != nullptr) ? v->IsGroundVehicle() : (vehtype == VehicleType::Train || vehtype == VehicleType::Road);

	SpriteID sprite = rtl ? SPR_ARROW_LEFT : SPR_ARROW_RIGHT;
	Dimension sprite_size = GetSpriteSize(sprite);
	if (v != nullptr && v->cur_real_order_index == order_index) {
		/* Draw two arrows before the next real order. */
		DrawSprite(sprite, PAL_NONE, rtl ? right -     sprite_size.width : left,                     y + ((int)GetCharacterHeight(FontSize::Normal) - (int)sprite_size.height) / 2);
		DrawSprite(sprite, PAL_NONE, rtl ? right - 2 * sprite_size.width : left + sprite_size.width, y + ((int)GetCharacterHeight(FontSize::Normal) - (int)sprite_size.height) / 2);
	} else if (v != nullptr && v->cur_implicit_order_index == order_index) {
		/* Draw one arrow before the next implicit order; the next real order will still get two arrows. */
		DrawSprite(sprite, PAL_NONE, rtl ? right -     sprite_size.width : left,                     y + ((int)GetCharacterHeight(FontSize::Normal) - (int)sprite_size.height) / 2);
	}

	const bool air_range = !timetable && R3RIsCoupleAirOrderRow(v, list, order_index);

	ExtendedTextColour colour{TextColour::Black};
	if (order->IsType(OT_IMPLICIT) || air_range) {
		colour = ExtendedTextColour{selected ? TextColour::Silver : TextColour::Grey, ExtendedTextColourFlag::NoShade};
	} else {
		if (selected) {
			colour = TextColour::White;
		} else {
			Colours order_colour = order->GetColour();
			if (order_colour != Colours::Invalid) colour = _colour_value[order_colour];
		}
	}

	DrawString(left, rtl ? right - 2 * sprite_size.width - 3 : middle, y, GetString(STR_ORDER_INDEX, order_index + 1), colour, AlignmentH::ForceRight);

	bool timetable_wait_time_valid = false;
	format_buffer line;

	switch (order->GetType()) {
		case OT_DUMMY:
			AppendStringInPlace(line, STR_INVALID_ORDER);
			break;

		case OT_IMPLICIT:
			AppendStringInPlace(line, STR_ORDER_GO_TO_STATION, STR_ORDER_GO_TO, order->GetDestination().ToStationID());
			if (!timetable) AppendStringInPlace(line, STR_ORDER_IMPLICIT);
			break;

		case OT_GOTO_STATION: {
			OrderLoadType load = order->GetLoadType();
			OrderUnloadType unload = order->GetUnloadType();
			/* R3R (第 424 轮, KI-607 C-5): an ownerless schedule has no vehicle, so the
			 * engine-level check falls back to the station facility type. */
			const bool valid_station = (v != nullptr) ? CanVehicleUseStation(v, Station::Get(order->GetDestination().ToStationID())) : R3RCanStationTypeBeUsed(vehtype, Station::Get(order->GetDestination().ToStationID()));

			AppendStringInPlace(line, valid_station ? STR_ORDER_GO_TO_STATION : STR_ORDER_GO_TO_STATION_CAN_T_USE_STATION,
					STR_ORDER_GO_TO + (ground_vehicle ? order->GetNonStopType() : 0),
					order->GetDestination().ToStationID());

			if (timetable) {
				/* Show only wait time in the timetable window. */
				if (order->GetWaitTime() > 0 || order->IsWaitTimetabled()) {
					auto [str, value] = GetTimetableParameters(order->GetWaitTime());
					AppendStringInPlace(line, order->IsWaitTimetabled() ? STR_TIMETABLE_STAY_FOR : STR_TIMETABLE_STAY_FOR_ESTIMATED, str, value);
				}
				timetable_wait_time_valid = true;
			} else {
				/* Show non-stop, refit and stop location only in the order window. */
				if (!(order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION)) {
					StringID str = _station_load_types[order->IsRefit()][to_underlying(unload)][to_underlying(load)];
					if (str != INVALID_STRING_ID) {
						if (order->IsRefit()) {
							AppendStringInPlace(line, str, order->IsAutoRefit() ? STR_ORDER_AUTO_REFIT_ANY : CargoSpec::Get(order->GetRefitCargo())->name);
						} else {
							AppendStringInPlace(line, str);
						}
					}
				}

				if (vehtype == VehicleType::Train && (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) == 0) {
					/* Only show the stopping location if other than the default chosen by the player. */
					if (!_settings_client.gui.hide_default_stop_location || order->GetStopLocation() != _settings_client.gui.stop_location) {
						AppendStringInPlace(line, STR_ORDER_STOP_LOCATION_NEAR_END + to_underlying(order->GetStopLocation()));
					}
				}
				if (vehtype == VehicleType::Road && order->GetRoadVehTravelDirection() != DiagDirection::Invalid) {
					line.push_back(' ');
					AppendStringInPlace(line, STR_ORDER_RV_DIR_NE + to_underlying(order->GetRoadVehTravelDirection()));
				}
			}
			/* 第 420 轮: 互斥标记改在命令文本后用括号表达（与前往车库的「等待调节班次」同风格），
			 * 订单窗口与时刻表窗口都要显示。第 455 轮加入第三个标记「到达后停止」，
			 * 三者共用同一个下拉框、彼此互斥，故用 else if 链。 */
			if (order->HasR3RStationSeparation()) {
				AppendStringInPlace(line, STR_ORDER_R3R_WAIT_SEPARATION_SUFFIX);
			} else if (order->HasR3RWaitDispatch()) {
				AppendStringInPlace(line, STR_ORDER_R3R_WAIT_DISPATCH_SUFFIX);
			} else if (order->HasR3RStopAtStation()) {
				AppendStringInPlace(line, STR_ORDER_R3R_STOP_AT_STATION_SUFFIX);
			}
			break;
		}

		case OT_GOTO_DEPOT:
			if (!(order->GetDepotActionType() & ODATFB_NEAREST_DEPOT)) {
				AppendStringInPlace(line, STR_ORDER_GO_TO_DEPOT_FORMAT, GetDepotOrderGoToString(*order), vehtype, order->GetDestination().ToDepotID());
			} else if (vehtype == VehicleType::Aircraft) {
				/* Going to the nearest hangar. */
				AppendStringInPlace(line, STR_ORDER_GO_TO_NEAREST_HANGAR_FORMAT, GetDepotOrderGoToString(*order));
			} else {
				/* Going to the nearest depot. */
				AppendStringInPlace(line, STR_ORDER_GO_TO_NEAREST_DEPOT_FORMAT, GetDepotOrderGoToString(*order), STR_ORDER_TRAIN_DEPOT + to_underlying(vehtype));
			}

			if (!timetable && (order->GetDepotActionType() & ODATFB_SELL)) {
				AppendStringInPlace(line, STR_ORDER_SELL_ORDER);
			} else {
				/* Do not show stopping in the depot in the timetable window. */
				if (!timetable && (order->GetDepotActionType() & ODATFB_HALT)) {
					AppendStringInPlace(line, STR_ORDER_STOP_ORDER);
				}

				/* Do not show refitting in the depot in the timetable window. */
				if (!timetable && order->IsRefit()) {
					AppendStringInPlace(line, (order->GetDepotActionType() & ODATFB_HALT) ? STR_ORDER_REFIT_STOP_ORDER : STR_ORDER_REFIT_ORDER, CargoSpec::Get(order->GetRefitCargo())->name);
				}
			}

			if (timetable) {
				if (order->GetWaitTime() > 0 || order->IsWaitTimetabled()) {
					auto [str, value] = GetTimetableParameters(order->GetWaitTime());
					AppendStringInPlace(line, order->IsWaitTimetabled() ? STR_TIMETABLE_STAY_FOR : STR_TIMETABLE_STAY_FOR_ESTIMATED, str, value);
				}
				timetable_wait_time_valid = !(order->GetDepotActionType() & ODATFB_HALT);
			}

			/* Show unbunching depot in both order and timetable windows. */
			if (order->GetDepotActionType() & ODATFB_UNBUNCH) {
				AppendStringInPlace(line, STR_ORDER_WAIT_TO_UNBUNCH);
			}
			break;

		case OT_GOTO_WAYPOINT: {
			StringID str = (order->GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) ? STR_ORDER_GO_NON_STOP_TO_WAYPOINT : STR_ORDER_GO_TO_WAYPOINT;
			if (order->GetWaypointFlags().Test(OrderWaypointFlag::Reverse)) str += STR_ORDER_GO_TO_WAYPOINT_REVERSE - STR_ORDER_GO_TO_WAYPOINT;
			AppendStringInPlace(line, str, order->GetDestination().ToStationID());
			if (timetable && order->IsWaitTimetabled()) {
				auto [str, value] = GetTimetableParameters(order->GetWaitTime());
				AppendStringInPlace(line, STR_TIMETABLE_STAY_FOR, str, value);
				timetable_wait_time_valid = true;
			}
			if (!timetable && vehtype == VehicleType::Road && order->GetRoadVehTravelDirection() != DiagDirection::Invalid) {
				line.push_back(' ');
				AppendStringInPlace(line, STR_ORDER_RV_DIR_NE + to_underlying(order->GetRoadVehTravelDirection()));
			}
			break;
		}

		case OT_CONDITIONAL: {
			auto get_station_params = [&order]() -> std::pair<StringParameter, StringParameter> {
				const Station *st = Station::GetIfValid(order->GetConditionStationID());
				if (st == nullptr) {
					return { STR_ORDER_CONDITIONAL_UNDEFINED_STATION, std::monostate{} };
				} else {
					return { STR_STATION_NAME, st->index };
				}
			};

			const OrderConditionVariable ocv = order->GetConditionVariable();
			/* handle some non-ordinary cases separately */
			if (ocv == OrderConditionVariable::Unconditionally) {
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_UNCONDITIONAL, order->GetConditionSkipToOrder() + 1);
			} else if (ocv == OrderConditionVariable::Percent) {
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_PERCENT_DISPLAY, order->GetConditionSkipToOrder() + 1,
						order->GetConditionValue());
			} else if (ocv == OrderConditionVariable::FreePlatforms) {
				auto [str, value] = get_station_params();
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_FREE_PLATFORMS_DISPLAY,
						order->GetConditionSkipToOrder() + 1,
						str,
						value,
						STR_ORDER_CONDITIONAL_COMPARATOR_HAS + to_underlying(order->GetConditionComparator()),
						order->GetConditionValue());
			} else if (ocv == OrderConditionVariable::SlotOccupancy) {
				StringID comparator;
				switch (order->GetConditionComparator()) {
					case OrderConditionComparator::IsTrue:
					case OrderConditionComparator::IsFalse:
					case OrderConditionComparator::Equal:
					case OrderConditionComparator::NotEqual: {
						comparator = _order_conditional_condition_occupancy[to_underlying(order->GetConditionComparator())];
						break;
					}
					default:
						NOT_REACHED();
				}
				if (TraceRestrictSlot::IsValidID(order->GetXData())) {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_SLOT,
							order->GetConditionSkipToOrder() + 1,
							order->GetXData(),
							comparator);
				} else {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_INVALID_SLOT,
							order->GetConditionSkipToOrder() + 1,
							STR_TRACE_RESTRICT_VARIABLE_UNDEFINED,
							comparator);
				}
			} else if (ocv == OrderConditionVariable::VehicleInSlot) {
				StringID comparator;
				switch (order->GetConditionComparator()) {
					case OrderConditionComparator::IsTrue:
					case OrderConditionComparator::IsFalse:
					case OrderConditionComparator::Equal:
					case OrderConditionComparator::NotEqual: {
						const StringID *strs = vehtype == VehicleType::Train ? _order_conditional_condition_is_in_slot : _order_conditional_condition_is_in_slot_non_train;
						comparator = strs[to_underlying(order->GetConditionComparator())];
						break;
					}
					default:
						NOT_REACHED();
				}
				if (TraceRestrictSlot::IsValidID(order->GetXData())) {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_IN_SLOT,
							order->GetConditionSkipToOrder() + 1,
							comparator,
							order->GetXData());
				} else {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_IN_INVALID_SLOT,
							order->GetConditionSkipToOrder() + 1,
							comparator,
							STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
				}
			} else if (ocv == OrderConditionVariable::VehicleInSlotGroup) {
				StringID comparator;
				switch (order->GetConditionComparator()) {
					case OrderConditionComparator::IsTrue:
					case OrderConditionComparator::IsFalse: {
						const StringID *strs = vehtype == VehicleType::Train ? _order_conditional_condition_is_in_slot : _order_conditional_condition_is_in_slot_non_train;
						comparator = strs[to_underlying(order->GetConditionComparator())];
						break;
					}
					default:
						NOT_REACHED();
				}
				if (TraceRestrictSlotGroup::IsValidID(order->GetXData())) {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_IN_SLOT_GROUP,
							order->GetConditionSkipToOrder() + 1,
							comparator,
							STR_TRACE_RESTRICT_SLOT_GROUP_NAME,
							order->GetXData());
				} else {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_IN_SLOT_GROUP,
							order->GetConditionSkipToOrder() + 1,
							comparator,
							STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED,
							std::monostate{});
				}
			} else if (ocv == OrderConditionVariable::CargoLoadPercentage) {
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_LOAD_PERCENTAGE_DISPLAY,
						order->GetConditionSkipToOrder() + 1,
						CargoSpec::Get(order->GetConditionValue())->name,
						STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator()),
						order->GetXData());
			} else if (ocv == OrderConditionVariable::CargoWaitingAmount || ocv == OrderConditionVariable::CargoWaitingAmountPercentage) {
				const bool percent_mode = (ocv == OrderConditionVariable::CargoWaitingAmountPercentage);
				std::array<StringParameter, 10> tmp_params{};

				tmp_params[0] = order->GetConditionSkipToOrder() + 1;
				tmp_params[1] = CargoSpec::Get(order->GetConditionValue())->name;
				std::tie(tmp_params[2], tmp_params[3]) = get_station_params();

				auto output_condition_value = [&](uint param_offset) {
					if (percent_mode) {
						bool refit = HasBit(order->GetXData2(), 16);
						StringID capacity_str = refit ? STR_ORDER_CONDITIONAL_CARGO_WAITING_PERCENT_CAPACITY_REFIT : STR_ORDER_CONDITIONAL_CARGO_WAITING_PERCENT_CAPACITY;
						_temp_special_strings[0] = GetString(capacity_str, order->GetXDataLow(), CargoSpec::Get(order->GetConditionValue())->name);
						tmp_params[param_offset] = SPECSTR_TEMP_START;
					} else {
						tmp_params[param_offset] = order->GetConditionValue();
						tmp_params[param_offset + 1] = order->GetXDataLow();
					}
				};

				StringID substr;
				if (!order->HasConditionViaStation()) {
					substr = percent_mode ? STR_ORDER_CONDITIONAL_CARGO_WAITING_GENERAL_DISPLAY : STR_ORDER_CONDITIONAL_CARGO_WAITING_AMOUNT_DISPLAY;
					tmp_params[4] = STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator());
					output_condition_value(5);
				} else {
					substr = percent_mode ? STR_ORDER_CONDITIONAL_CARGO_WAITING_GENERAL_VIA_DISPLAY : STR_ORDER_CONDITIONAL_CARGO_WAITING_AMOUNT_VIA_DISPLAY;
					const Station *via_st = Station::GetIfValid(order->GetConditionViaStationID());
					if (via_st == nullptr) {
						tmp_params[4] = STR_ORDER_CONDITIONAL_UNDEFINED_STATION;
					} else {
						tmp_params[4] = STR_STATION_NAME;
						tmp_params[5] = via_st->index;
					}
					tmp_params[6] = STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator());
					output_condition_value(7);
				}
				AppendStringWithArgsInPlace(line, substr, tmp_params);
			} else if (ocv == OrderConditionVariable::CounterValue) {
				if (TraceRestrictCounter::IsValidID(order->GetXDataHigh())) {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_COUNTER,
							order->GetConditionSkipToOrder() + 1,
							order->GetXDataHigh(),
							STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator()),
							order->GetXDataLow());
				} else {
					AppendStringInPlace(line, STR_ORDER_CONDITIONAL_INVALID_COUNTER,
							order->GetConditionSkipToOrder() + 1,
							STR_TRACE_RESTRICT_VARIABLE_UNDEFINED,
							STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator()),
							order->GetXDataLow());
				}
			} else if (ocv == OrderConditionVariable::TimeDate) {
				AppendStringInPlace(line, (order->GetConditionValue() == TRTDVF_HOUR_MINUTE) ? STR_ORDER_CONDITIONAL_TIME_HHMM : STR_ORDER_CONDITIONAL_NUM,
						order->GetConditionSkipToOrder() + 1,
						STR_TRACE_RESTRICT_TIME_MINUTE_ITEM + order->GetConditionValue(),
						STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator()),
						order->GetXData());
			} else if (ocv == OrderConditionVariable::Timetable) {
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_TIMETABLE,
						order->GetConditionSkipToOrder() + 1,
						STR_TRACE_RESTRICT_TIMETABLE_LATENESS + order->GetConditionValue(),
						STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(order->GetConditionComparator()),
						order->GetXData());
			} else if (ocv == OrderConditionVariable::DispatchSlot) {
				const DispatchSchedule *selected_schedule = nullptr;
				uint16_t schedule_id = order->GetConditionDispatchScheduleID();
				std::string schedule_str;
				if (schedule_id != UINT16_MAX) {
					bool have_name = false;
					/* R3R (第 424 轮, KI-607 C-5): an ownerless schedule keeps its own dispatch
					 * table on the OrderList, so the name is available there too. */
					const OrderList *const dispatch_list = (v != nullptr) ? v->GetEffectiveOrders() : list;
					if (dispatch_list != nullptr && schedule_id < dispatch_list->GetScheduledDispatchScheduleCount()) {
						const DispatchSchedule &ds = dispatch_list->GetDispatchScheduleByIndex(schedule_id);
						selected_schedule = &ds;
						if (!ds.ScheduleName().empty()) {
							schedule_str = ds.ScheduleName();
							have_name = true;
						}
					}
					if (!have_name) {
						schedule_str = GetString(STR_TIMETABLE_ASSIGN_SCHEDULE_ID, schedule_id + 1);
					}
				} else {
					schedule_str = GetString(STR_TIMETABLE_ASSIGN_SCHEDULE_NONE);
				}

				const uint16_t value = order->GetConditionValue();
				StringID cond_str;
				switch ((OrderDispatchConditionModes)GB(value, ODCB_MODE_START, ODCB_MODE_COUNT)) {
					case ODCM_FIRST_LAST:
						cond_str = STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_FIRST + ((order->GetConditionComparator() == OrderConditionComparator::IsFalse) ? 1 : 0) +
								(HasBit(value, ODFLCB_LAST_SLOT) ? 2 : 0);
						break;

					case OCDM_TAG: {
						StringID str = (order->GetConditionComparator() == OrderConditionComparator::IsFalse) ? STR_ORDER_CONDITIONAL_DISPATCH_SLOT_DOESNT_HAVE_TAG : STR_ORDER_CONDITIONAL_DISPATCH_SLOT_HAS_TAG;
						uint tag_id = GB(value, ODFLCB_TAG_START, ODFLCB_TAG_COUNT);
						std::string_view name;
						if (selected_schedule != nullptr) {
							name = selected_schedule->GetSupplementaryName(DispatchSchedule::SupplementaryNameType::DepartureTag, tag_id);
							if (!name.empty()) str++;
						}
						_temp_special_strings[0] = GetString(str, tag_id + 1, name);
						cond_str = SPECSTR_TEMP_START;
						break;
					}

					case OCDM_ROUTE_ID: {
						uint16_t route_id = order->GetXData2Low();
						uint stroffset = (order->GetConditionComparator() == OrderConditionComparator::IsFalse) ? 1 : 0;
						if (route_id == 0) {
							cond_str = STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_DEF_ROUTE + stroffset;
						} else {
							std::string_view name;
							if (selected_schedule != nullptr) {
								name = selected_schedule->GetSupplementaryName(DispatchSchedule::SupplementaryNameType::RouteID, route_id);
							}
							if (name.empty()) name = GetStringPtr(STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED);
							_temp_special_strings[0] = GetString(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_ROUTE + stroffset, name);
							cond_str = SPECSTR_TEMP_START;
						}
						break;
					}

					default:
						cond_str = STR_UNDEFINED;
						break;
				}

				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_DISPATCH_SLOT_DISPLAY,
						order->GetConditionSkipToOrder() + 1,
						std::move(schedule_str),
						STR_TRACE_RESTRICT_DISPATCH_SLOT_NEXT + GB(value, ODCB_SRC_START, ODCB_SRC_COUNT),
						cond_str);
			} else if (ocv == OrderConditionVariable::CargoAcceptance) {
				auto [str, value] = get_station_params();
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_CARGO_ACCEPTANCE,
						order->GetConditionSkipToOrder() + 1,
						str,
						value,
						STR_ORDER_CONDITIONAL_COMPARATOR_ACCEPTS + to_underlying(order->GetConditionComparator()) - to_underlying(OrderConditionComparator::IsTrue),
						CargoSpec::Get(order->GetConditionValue())->name);
			} else if (ocv == OrderConditionVariable::CargoWaiting) {
				auto [str, value] = get_station_params();
				AppendStringInPlace(line, STR_ORDER_CONDITIONAL_CARGO_WAITING_DISPLAY,
						order->GetConditionSkipToOrder() + 1,
						str,
						value,
						STR_ORDER_CONDITIONAL_COMPARATOR_HAS + to_underlying(order->GetConditionComparator()) - to_underlying(OrderConditionComparator::IsTrue),
						CargoSpec::Get(order->GetConditionValue())->name);
			} else {
				OrderConditionComparator occ = order->GetConditionComparator();
				uint value = order->GetConditionValue();
				if (ocv == OrderConditionVariable::MaxSpeed) {
					value = ConvertSpeedToDisplaySpeed(value, vehtype);
				}
				AppendStringInPlace(line, (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) ? STR_ORDER_CONDITIONAL_TRUE_FALSE : STR_ORDER_CONDITIONAL_NUM,
						order->GetConditionSkipToOrder() + 1,
						(ocv == OrderConditionVariable::FreePlatforms) ? STR_ORDER_CONDITIONAL_NEXT_STATION : OrderStringForVariable(v, ocv),
						STR_ORDER_CONDITIONAL_COMPARATOR_EQUALS + to_underlying(occ),
						value);
			}

			if (timetable && (order->IsWaitTimetabled() || order->GetWaitTime() > 0)) {
				auto [str, value] = GetTimetableParameters(order->GetWaitTime());
				AppendStringInPlace(line, order->IsWaitTimetabled() ? STR_TIMETABLE_AND_TRAVEL_FOR : STR_TIMETABLE_AND_TRAVEL_FOR_ESTIMATED, str, value);
			}

			break;
		}

		case OT_DECOUPLE: {
			switch (order->GetDecoupleBoundaryMode()) {
				case DecoupleBoundaryMode::Auto: {
					/* R3R (第 629 轮, KI-864): 不再显示模糊的“解挂尾部段”。Auto 实际解下
					 * 最后一个耦合段，即切在倒数第二段与最后一段之间；有车辆时按原生
					 * “在第 n 段与第 n+1 段之间解挂”表述显示实际切点（两段链即“第 1 段与
					 * 第 2 段”），无车辆（无主排程编辑器）或段数不足时用“解挂最后一段”。 */
					uint coupled = 0;
					if (v != nullptr && v->type == VehicleType::Train) {
						const Train *head = Train::From(v->First());
						if (head != nullptr) {
							for (const Train *t = head->GetNextVehicle(); t != nullptr; t = t->GetNextVehicle()) {
								if (t->IsSegmentFront()) coupled++;
							}
						}
					}
					if (coupled > 0) {
						AppendStringInPlace(line, STR_ORDER_DECOUPLE_DETAILS_HEAD, coupled, coupled + 1);
					} else {
						AppendStringInPlace(line, STR_ORDER_DECOUPLE_DETAILS_AUTO);
					}
					break;
				}

				case DecoupleBoundaryMode::TailSegments:
					AppendStringInPlace(line, STR_ORDER_DECOUPLE_DETAILS, order->GetDecoupleBoundaryValue());
					break;

				case DecoupleBoundaryMode::HeadBoundary: {
					const uint8_t boundary = order->GetDecoupleBoundaryValue();
					AppendStringInPlace(line, STR_ORDER_DECOUPLE_DETAILS_HEAD, boundary, boundary + 1);
					break;
				}

				case DecoupleBoundaryMode::End:
					NOT_REACHED();
			}
			break;
		}

		case OT_GOTO_COUPLE: {
			StringID load_str = STR_ORDER_COUPLE_ANY + to_underlying(order->GetCoupleLoad());
			if (order->GetCoupleIsDepot()) {
				AppendStringInPlace(line, STR_ORDER_GO_TO_COUPLE_DEPOT, vehtype, order->GetDestination().ToDepotID());
			} else {
				AppendStringInPlace(line, STR_ORDER_GO_TO_COUPLE_STATION, order->GetDestination().ToStationID());
			}
			if (order->HasCoupleCargoType()) {
				AppendStringInPlace(line, STR_ORDER_GO_TO_COUPLE_CARGO, CargoSpec::Get(order->GetCoupleCargoType())->name);
			} else if (load_str != STR_ORDER_COUPLE_ANY) {
				AppendStringInPlace(line, load_str);
			}
			/* R3R (第 455 轮, KI-649): name the temporary couple group on the line itself. */
			if (R3RHasTemporaryCoupleGroup(order)) {
				AppendStringInPlace(line, STR_ORDER_COUPLE_TEMP_GROUP_SUFFIX, CoupleTempGroupLabel(order));
			}
			/* R3R (第 620 轮): 「前往挂接」若带重连运行属性，在命令后注明与被动方重连运行。 */
			if (order->HasCoupleRecoupleRun()) {
				AppendStringInPlace(line, STR_ORDER_COUPLE_RECOUPLE_RUN_SUFFIX);
			}
			break;
		}

		case OT_WAIT_COUPLE:
			AppendStringInPlace(line, STR_ORDER_WAIT_COUPLE);
			/* R3R (第 455 轮, KI-649): a waiting order offers itself to a group too (KI-225). */
			if (R3RHasTemporaryCoupleGroup(order)) {
				AppendStringInPlace(line, STR_ORDER_COUPLE_TEMP_GROUP_SUFFIX, CoupleTempGroupLabel(order));
			}
			break;

		case OT_COUPLE_END:
			/* (KI-541) Closing marker of the reference block which follows a
			 * #OT_GOTO_COUPLE order. It is not a command; the rows above it are
			 * reference only and the marker itself ends that block. */
			AppendStringInPlace(line, STR_ORDER_R3R_COUPLE_END);
			break;

		case OT_SLOT: {
			StringID str;
			switch (order->GetSlotSubType()) {
				case OSST_RELEASE:
					str = STR_ORDER_RELEASE_SLOT;
					break;

				case OSST_TRY_ACQUIRE:
					str = STR_ORDER_TRY_ACQUIRE_SLOT;
					break;

				default:
					NOT_REACHED();
					break;
			}
			if (order->GetDestination() == INVALID_TRACE_RESTRICT_SLOT_ID) {
				AppendStringInPlace(line, str, STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED, std::monostate{});
			} else {
				AppendStringInPlace(line, str, STR_TRACE_RESTRICT_SLOT_NAME, order->GetDestination().base());
			}
			break;
		}

		case OT_SLOT_GROUP: {
			StringID str;
			switch (order->GetSlotGroupSubType()) {
				case OSGST_RELEASE:
					str = STR_ORDER_RELEASE_SLOT_GROUP;
					break;

				default:
					NOT_REACHED();
					break;
			}
			if (order->GetDestination() == INVALID_TRACE_RESTRICT_SLOT_GROUP) {
				AppendStringInPlace(line, str, STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED, std::monostate{});
			} else {
				/* R3R (第 424 轮, KI-607 C-5): an ownerless schedule is checked against the
				 * company allowed to edit it, which the editor passes in as `owner`. */
				const CompanyID slot_owner = (v != nullptr) ? v->owner : owner;
				const StringID warning = (slot_owner != CompanyID::Invalid()) ? GetSlotGroupWarning(order->GetDestination().ToSlotGroupID(), slot_owner) : STR_NULL;
				AppendStringInPlace(line, str, warning != STR_NULL ? warning : STR_TRACE_RESTRICT_SLOT_GROUP_NAME, order->GetDestination().base());
			}
			break;
		}

		case OT_COUNTER: {
			StringID str;
			switch (static_cast<TraceRestrictCounterCondOpField>(order->GetCounterOperation())) {
				case TRCCOF_INCREASE:
					str = STR_TRACE_RESTRICT_COUNTER_INCREASE_ITEM;
					break;

				case TRCCOF_DECREASE:
					str = STR_TRACE_RESTRICT_COUNTER_DECREASE_ITEM;
					break;

				case TRCCOF_SET:
					str = STR_TRACE_RESTRICT_COUNTER_SET_ITEM;
					break;

				default:
					NOT_REACHED();
					break;
			}
			if (order->GetDestination() == INVALID_TRACE_RESTRICT_COUNTER_ID) {
				AppendStringInPlace(line, str, STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED, std::monostate{}, order->GetXData());
			} else {
				AppendStringInPlace(line, str, STR_TRACE_RESTRICT_COUNTER_NAME, order->GetDestination(), order->GetXData());
			}
			break;
		}

		case OT_LABEL: {
			auto get_destination_string = [&]() -> StringID {
				if (Waypoint::IsValidID(order->GetDestination().ToStationID())) {
					return STR_WAYPOINT_NAME;
				} else {
					return STR_STATION_NAME;
				}
			};
			switch (order->GetLabelSubType()) {
				case OLST_TEXT: {
					const char *text = order->GetLabelText();
					AppendStringInPlace(line, STR_ORDER_LABEL_TEXT, StrEmpty(text) ? "" : text);
					break;
				}

				case OLST_DEPARTURES_VIA:
					AppendStringInPlace(line, STR_ORDER_LABEL_DEPARTURES_VIA, STR_ORDER_LABEL_DEPARTURES_SHOW_AS_VIA,
							get_destination_string(), order->GetDestination().ToStationID());
					break;

				case OLST_DEPARTURES_REMOVE_VIA:
					AppendStringInPlace(line, STR_ORDER_LABEL_DEPARTURES_VIA, STR_ORDER_LABEL_DEPARTURES_REMOVE_VIA,
							get_destination_string(), order->GetDestination().ToStationID());
					break;

				case OLST_ERROR:
					switch (order->GetLabelError()) {
						case OrderLabelError::ParseError:
							AppendStringInPlace(line, STR_ORDER_PARSE_ERROR);
							break;

						default:
							AppendStringInPlace(line, STR_ORDER_UNKNOWN_ERROR);
							break;
					}
					break;

				default:
					AppendStringInPlace(line, STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED);
					break;
			}
			break;
		}

		default: NOT_REACHED();
	}

	/* Check range for aircraft. R3R (KI-604): this is where the ownerless schedule editor
	 * crashed -- \a v is nullptr there (crash report: DrawOrderString, fault address 0x3C,
	 * i.e. the `type` member of a null Vehicle), so every vehicle-dependent decoration
	 * below is skipped rather than dereferenced. */
	if (v != nullptr && v->type == VehicleType::Aircraft && Aircraft::From(v)->GetRange() > 0 && order->IsGotoOrder()) {
		const Order *next = v->GetEffectiveOrders()->GetNext(order);
		if (GetOrderDistance(order, next, v) > Aircraft::From(v)->acache.cached_max_range_sqr) {
			AppendStringInPlace(line, STR_ORDER_OUT_OF_RANGE);
		}
	}

	if (timetable && timetable_wait_time_valid && order->GetLeaveType() != OLT_NORMAL) {
		AppendStringInPlace(line, STR_TIMETABLE_LEAVE_EARLY_ORDER + order->GetLeaveType() - OLT_LEAVE_EARLY);
	}

	/* (KI-541) Mark the rows inside an air range: they are a reference written by
	 * the player between GOTO_COUPLE and COUPLE_END, never a command executed.
	 * The closing marker belongs to the range but is not itself a placeholder.
	 * R3R (第 620 轮): 括号注明来源 —— 手动填写的写「手动填充」，重连运行填充的写
	 * 「与另一列车重连运行」，不再一律写「自动填充」。 */
	if (air_range && !order->IsType(OT_COUPLE_END)) {
		AppendStringInPlace(line, R3RIsCoupleRecoupleRunOrderRow(v, list, order_index) ? STR_ORDER_R3R_RECOUPLE_FILLED : STR_ORDER_R3R_MANUAL_FILLED);
	}

	/* R3R (第 581 轮): 提前配对的两个提示后缀。
	 *  - 挂接命令那行：在命令 N 完成后等待配对；
	 *  - 锚点那行：为命令 M 提前准备配对。
	 * 序号就是列表左侧显示的那个数字（STR_ORDER_INDEX 画的 order_index + 1）。 */
	if (list != nullptr) {
		if (order->HasCouplePrepAnchor() && R3RCouplePrepAnchorValid(list, static_cast<VehicleOrderID>(order_index))) {
			AppendStringInPlace(line, STR_ORDER_COUPLE_PREP_PAIR_SUFFIX, order->GetCouplePrepAnchor() + 1);
		} else {
			const VehicleOrderID prep_user = R3RCouplePrepAnchorUser(list, static_cast<VehicleOrderID>(order_index));
			if (prep_user != INVALID_VEH_ORDER_ID) {
				AppendStringInPlace(line, STR_ORDER_R3R_PREP_FOR_COUPLE_SUFFIX, prep_user + 1);
				/* R3R (第 623 轮, KI-852): 锚点行同样显示它提前继承的临时挂接分组
				 * （属性属于未来那条挂接命令；窗口内该身份已生效）。 */
				const Order *const prep_order = list->GetOrderAt(prep_user);
				if (R3RHasTemporaryCoupleGroup(prep_order)) {
					AppendStringInPlace(line, STR_ORDER_COUPLE_TEMP_GROUP_SUFFIX, CoupleTempGroupLabel(prep_order));
				}
			}
		}
	}

	int edge = DrawString(rtl ? left : middle, rtl ? middle : right, y, line, colour);
	line.clear();

	/* R3R (第 424 轮, KI-607 C-5): the dispatch tail note only needs the dispatch table,
	 * which an ownerless schedule keeps on its own OrderList. A vehicle asks its
	 * ScheduledDispatch flag; an ownerless schedule asks whether that table is non-empty. */
	const OrderList *const tail_dispatch_list = (v != nullptr) ? v->GetEffectiveOrders() : list;
	const bool tail_has_dispatch = (v != nullptr) ? v->vehicle_flags.Test(VehicleFlag::ScheduledDispatch) : (tail_dispatch_list != nullptr && tail_dispatch_list->GetScheduledDispatchScheduleCount() > 0);
	if (tail_has_dispatch && order->IsScheduledDispatchOrder(false) && edge != 0) {
		StringID str = (order->IsWaitTimetabled() || !timetable) ? STR_TIMETABLE_SCHEDULED_DISPATCH_ORDER : STR_TIMETABLE_SCHEDULED_DISPATCH_ORDER_NO_WAIT_TIME;
		const DispatchSchedule &ds = tail_dispatch_list->GetDispatchScheduleByIndex(order->GetDispatchScheduleIndex());
		if (!ds.ScheduleName().empty()) {
			AppendStringInPlace(line, str, STR_TIMETABLE_SCHEDULED_DISPATCH_ORDER_NAMED_SCHEDULE, ds.ScheduleName());
		} else {
			AppendStringInPlace(line, str, tail_dispatch_list->GetScheduledDispatchScheduleCount() > 1 ? STR_TIMETABLE_SCHEDULED_DISPATCH_ORDER_SCHEDULE_INDEX : STR_EMPTY,
					order->GetDispatchScheduleIndex() + 1);
		}
		edge = DrawString(rtl ? left : edge + 3, rtl ? edge - 3 : right, y, line, colour);
	}

	if (timetable && (timetable_wait_time_valid || order->IsType(OT_CONDITIONAL)) && order->IsWaitFixed() && edge != 0) {
		Dimension lock_d = GetSpriteSize(SPR_LOCK);
		DrawPixelInfo tmp_dpi;
		if (FillDrawPixelInfo(&tmp_dpi, rtl ? left : middle, y, rtl ? middle - left : right - middle, lock_d.height)) {
			AutoRestoreBackup dpi_backup(_cur_dpi, &tmp_dpi);

			DrawSprite(SPR_LOCK, PAL_NONE, rtl ? edge - 3 - lock_d.width - left : edge + 3 - middle, 0);
		}
	}
}

/**
 * Get the order command a vehicle can do in a given tile.
 * @param v Vehicle involved.
 * @param tile Tile being queried.
 * @return The order associated to vehicle v in given tile (or empty order if vehicle can do nothing in the tile).
 */
static Order GetOrderCmdFromTile(const Vehicle *v, TileIndex tile)
{
	/* Override the index as it is not coming from a pool, so would not be initialised correctly. */
	Order order;

	/* check depot first */
	if (IsDepotTypeTile(tile, (TransportType)(uint)v->type) && IsInfraTileUsageAllowed(v->type, v->owner, tile)) {
		if (v->type == VehicleType::Road && ((GetPresentRoadTypes(tile) & RoadVehicle::From(v)->compatible_roadtypes).None())) {
			order.Free();
			return order;
		}
		order.MakeGoToDepot(GetDepotDestinationIndex(tile),
				{OrderDepotTypeFlag::PartOfOrders},
				((_settings_client.gui.new_nonstop || _settings_game.order.nonstop_only) && v->IsGroundVehicle()) ? ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS : ONSF_STOP_EVERYWHERE);

		if (_ctrl_pressed) order.SetDepotOrderType((order.GetDepotOrderType() ^ OrderDepotTypeFlags{OrderDepotTypeFlag::Service}));

		return order;
	}

	/* check rail waypoint */
	if (IsRailWaypointTile(tile) &&
			v->type == VehicleType::Train &&
			IsInfraTileUsageAllowed(VehicleType::Train, v->owner, tile)) {
		order.MakeGoToWaypoint(GetStationIndex(tile));
		if (_settings_client.gui.new_nonstop != _ctrl_pressed || _settings_game.order.nonstop_only) order.SetNonStopType(ONSF_NO_STOP_AT_ANY_STATION);
		return order;
	}

	/* check road waypoint */
	if (IsRoadWaypointTile(tile) &&
			v->type == VehicleType::Road &&
			IsInfraTileUsageAllowed(VehicleType::Road, v->owner, tile)) {
		order.MakeGoToWaypoint(GetStationIndex(tile));
		if (_settings_client.gui.new_nonstop != _ctrl_pressed || _settings_game.order.nonstop_only) order.SetNonStopType(ONSF_NO_STOP_AT_ANY_STATION);
		return order;
	}

	/* check buoy (no ownership) */
	if (IsBuoyTile(tile) && v->type == VehicleType::Ship) {
		order.MakeGoToWaypoint(GetStationIndex(tile));
		return order;
	}

	/* check for station or industry with neutral station */
	if (IsTileType(tile, TileType::Station) || IsTileType(tile, TileType::Industry)) {
		const Station *st = nullptr;

		if (IsTileType(tile, TileType::Station)) {
			st = Station::GetByTile(tile);
		} else {
			const Industry *in = Industry::GetByTile(tile);
			st = in->neutral_station;
		}
		if (st != nullptr && IsInfraUsageAllowed(v->type, v->owner, st->owner)) {
			StationFacilities facil;
			switch (v->type) {
				case VehicleType::Ship:     facil = StationFacility::Dock;    break;
				case VehicleType::Train:    facil = StationFacility::Train;   break;
				case VehicleType::Aircraft: facil = StationFacility::Airport; break;
				case VehicleType::Road:     facil = {StationFacility::BusStop, StationFacility::TruckStop}; break;
				default: NOT_REACHED();
			}
			if (st->facilities.Any(facil)) {
				order.MakeGoToStation(st->index);
				if (_ctrl_pressed) order.SetLoadType(OrderLoadType::FullLoadAny);
				if ((_settings_client.gui.new_nonstop || _settings_game.order.nonstop_only) && v->IsGroundVehicle()) order.SetNonStopType(ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS);
				order.SetStopLocation(v->type == VehicleType::Train ? _settings_client.gui.stop_location : OrderStopLocation::FarEnd);
				return order;
			}
		}
	}

	/* not found */
	order.Free();
	return order;
}

/**
 * R3R (第 426 轮, REG-426-A / R-1): GetOrderCmdFromTile() for callers which have no vehicle at
 * hand, i.e. the editor of an ownerless (loose) schedule.
 *
 * Only the vehicle type and the owner of the vehicle are used, so they are passed in directly.
 * The road-depot check against the vehicle's compatible road types cannot be done without a
 * vehicle; an ownerless schedule has no road vehicle which could be incompatible, so it is
 * skipped here.
 * @param vtype Vehicle type the order is made for.
 * @param company Company which owns the schedule.
 * @param tile Tile being queried.
 * @return The order for the given tile, or an empty order when nothing can be ordered there.
 */
static Order GetLooseOrderCmdFromTile(VehicleType vtype, CompanyID company, TileIndex tile)
{
	/* Override the index as it is not coming from a pool, so would not be initialised correctly. */
	Order order;

	const bool ground_vehicle = (vtype == VehicleType::Train || vtype == VehicleType::Road);

	/* check depot first */
	if (IsDepotTypeTile(tile, (TransportType)(uint)vtype) && IsInfraTileUsageAllowed(vtype, company, tile)) {
		order.MakeGoToDepot(GetDepotDestinationIndex(tile),
				{OrderDepotTypeFlag::PartOfOrders},
				((_settings_client.gui.new_nonstop || _settings_game.order.nonstop_only) && ground_vehicle) ? ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS : ONSF_STOP_EVERYWHERE);

		if (_ctrl_pressed) order.SetDepotOrderType((order.GetDepotOrderType() ^ OrderDepotTypeFlags{OrderDepotTypeFlag::Service}));

		return order;
	}

	/* check rail waypoint */
	if (IsRailWaypointTile(tile) &&
			vtype == VehicleType::Train &&
			IsInfraTileUsageAllowed(VehicleType::Train, company, tile)) {
		order.MakeGoToWaypoint(GetStationIndex(tile));
		if (_settings_client.gui.new_nonstop != _ctrl_pressed || _settings_game.order.nonstop_only) order.SetNonStopType(ONSF_NO_STOP_AT_ANY_STATION);
		return order;
	}

	/* check road waypoint */
	if (IsRoadWaypointTile(tile) &&
			vtype == VehicleType::Road &&
			IsInfraTileUsageAllowed(VehicleType::Road, company, tile)) {
		order.MakeGoToWaypoint(GetStationIndex(tile));
		if (_settings_client.gui.new_nonstop != _ctrl_pressed || _settings_game.order.nonstop_only) order.SetNonStopType(ONSF_NO_STOP_AT_ANY_STATION);
		return order;
	}

	/* check buoy (no ownership) */
	if (IsBuoyTile(tile) && vtype == VehicleType::Ship) {
		order.MakeGoToWaypoint(GetStationIndex(tile));
		return order;
	}

	/* check for station or industry with neutral station */
	if (IsTileType(tile, TileType::Station) || IsTileType(tile, TileType::Industry)) {
		const Station *st = nullptr;

		if (IsTileType(tile, TileType::Station)) {
			st = Station::GetByTile(tile);
		} else {
			const Industry *in = Industry::GetByTile(tile);
			st = in->neutral_station;
		}
		if (st != nullptr && IsInfraUsageAllowed(vtype, company, st->owner)) {
			StationFacilities facil;
			switch (vtype) {
				case VehicleType::Ship:     facil = StationFacility::Dock;    break;
				case VehicleType::Train:    facil = StationFacility::Train;   break;
				case VehicleType::Aircraft: facil = StationFacility::Airport; break;
				case VehicleType::Road:     facil = {StationFacility::BusStop, StationFacility::TruckStop}; break;
				default: NOT_REACHED();
			}
			if (st->facilities.Any(facil)) {
				order.MakeGoToStation(st->index);
				if (_ctrl_pressed) order.SetLoadType(OrderLoadType::FullLoadAny);
				if ((_settings_client.gui.new_nonstop || _settings_game.order.nonstop_only) && ground_vehicle) order.SetNonStopType(ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS);
				order.SetStopLocation(vtype == VehicleType::Train ? _settings_client.gui.stop_location : OrderStopLocation::FarEnd);
				return order;
			}
		}
	}

	/* not found */
	order.Free();
	return order;
}

/** Hotkeys for order window. */
enum OrderHotKeys : int32_t {
	OHK_SKIP,
	OHK_DELETE,
	OHK_GOTO,
	OHK_NONSTOP,
	OHK_VIA,
	OHK_FULLLOAD,
	OHK_UNLOAD,
	OHK_NEAREST_DEPOT,
	OHK_ALWAYS_SERVICE,
	OHK_TRANSFER,
	OHK_NO_UNLOAD,
	OHK_NO_LOAD,
	OHK_REFIT,
	OHK_DUPLICATE,
	OHK_RETARGET_JUMP,
	OHK_CLOSE,
};

/**
 * %Order window code for all vehicles.
 *
 * At the bottom of the window two button rows are located for changing the orders of the vehicle.
 *
 * \section top-row Top row
 * The top-row is for manipulating an individual order. What row is displayed depends on the type of vehicle, and whether or not you are the owner of the vehicle.
 *
 * The top-row buttons of one of your trains or road vehicles is one of the following three cases:
 * \verbatim
 * +-----------------+-----------------+-----------------+-----------------+
 * |    NON-STOP     |    FULL_LOAD    |     UNLOAD      |      REFIT      | (normal)
 * +-----------------+-----+-----------+-----------+-----+-----------------+
 * |       COND_VAR        |    COND_COMPARATOR    |      COND_VALUE       | (for conditional orders)
 * +-----------------+-----+-----------+-----------+-----+-----------------+
 * |    NON-STOP     |      REFIT      |     SERVICE     |     (empty)     | (for depot orders)
 * +-----------------+-----------------+-----------------+-----------------+
 * \endverbatim
 *
 * Airplanes and ships have one of the following three top-row button rows:
 * \verbatim
 * +-----------------+-----------------+-----------------+
 * |    FULL_LOAD    |     UNLOAD      |      REFIT      | (normal)
 * +-----------------+-----------------+-----------------+
 * |    COND_VAR     | COND_COMPARATOR |   COND_VALUE    | (for conditional orders)
 * +-----------------+--------+--------+-----------------+
 * |            REFIT         |          SERVICE         | (for depot order)
 * +--------------------------+--------------------------+
 * \endverbatim
 *
 * \section bottom-row Bottom row
 * The second row (the bottom row) is for manipulating the list of orders:
 * \verbatim
 * +-----------------+-----------------+-----------------+
 * |      SKIP       |     DELETE      |      GOTO       |
 * +-----------------+-----------------+-----------------+
 * \endverbatim
 *
 * For vehicles of other companies, both button rows are not displayed.
 */
/**
 * R3R (KI-600 / C-8 E-2): host abstraction of the orders window.
 *
 * The orders window used to know only "a vehicle", the window number being the
 * VehicleID. To be able to edit an **ownerless** schedule (an OrderList no
 * vehicle owns, see IsR3RLooseSchedule()) the host is split into four pieces:
 * vehicle, order list, company and vehicle type.
 *
 * Stage 1 only unifies the data source: when a vehicle is bound, GetOrders()
 * still calls veh->GetEffectiveOrders() on every access (the effective list can
 * change while control is borrowed, so it must not be cached). Behaviour is
 * therefore identical to before.
 */
struct OrderHost {
	const Vehicle *veh = nullptr;              ///< Bound vehicle; nullptr for an ownerless schedule.
	OrderList *orders = nullptr;               ///< Ownerless schedule; ignored when \c veh is set.
	CompanyID company = CompanyID::Invalid();  ///< Company the window belongs to.
	VehicleType vtype = VehicleType::Invalid;  ///< Vehicle type; supplied by the caller when ownerless.

	/** Currently effective order list: dynamic when a vehicle is bound, fixed otherwise. */
	OrderList *GetOrders() const
	{
		return this->veh != nullptr ? this->veh->GetEffectiveOrders() : this->orders;
	}
};

struct OrdersWindow : public GeneralVehicleWindow {
private:
	/** Under what reason are we using the PlaceObject functionality? */
	enum OrderPlaceObjectState : uint8_t {
		OPOS_NONE,
		OPOS_GOTO,
		OPOS_CONDITIONAL,
		OPOS_SHARE,
		OPOS_INSERT_FROM_VEHICLE,
		OPOS_COND_VIA,
		OPOS_COND_STATION,
		OPOS_CONDITIONAL_RETARGET,
		OPOS_DEPARTURE_VIA,
		OPOS_END,
	};

	/** Displayed planes of the #NWID_SELECTION widgets. */
	enum DisplayPane : uint8_t {
		/* WID_O_SEL_TOP_ROW_GROUNDVEHICLE */
		DP_GROUNDVEHICLE_ROW_NORMAL      = 0, ///< Display the row for normal/depot orders in the top row of the train/rv order window.
		DP_GROUNDVEHICLE_ROW_CONDITIONAL = 1, ///< Display the row for conditional orders in the top row of the train/rv order window.
		DP_GROUNDVEHICLE_ROW_SLOT        = 2, ///< Display the row for release slot orders in the top row of the train/rv order window.
		DP_GROUNDVEHICLE_ROW_COUNTER     = 3, ///< Display the row for change counter orders in the top row of the train/rv order window.
		DP_GROUNDVEHICLE_ROW_TEXT_LABEL  = 4, ///< Display the row for text label orders in the top row of the train/rv order window.
		DP_GROUNDVEHICLE_ROW_DEPARTURES  = 5, ///< Display the row for departure via label orders in the top row of the train/rv order window.
		DP_GROUNDVEHICLE_ROW_EMPTY       = 6, ///< Display the row for no buttons in the top row of the train/rv order window.

		/* WID_O_SEL_TOP_LEFT */
		DP_LEFT_LOAD       = 0, ///< Display 'load' in the left button of the top row of the train/rv order window.
		DP_LEFT_REFIT      = 1, ///< Display 'refit' in the left button of the top row of the train/rv order window.
		DP_LEFT_REVERSE    = 2, ///< Display 'reverse' in the left button of the top row of the train/rv order window.

		/* WID_O_SEL_TOP_MIDDLE */
		DP_MIDDLE_UNLOAD   = 0, ///< Display 'unload' in the middle button of the top row of the train/rv order window.
		DP_MIDDLE_SERVICE  = 1, ///< Display 'service' in the middle button of the top row of the train/rv order window.

		/* WID_O_SEL_TOP_RIGHT */
		DP_RIGHT_EMPTY     = 0, ///< Display an empty panel in the right button of the top row of the train/rv order window.
		DP_RIGHT_REFIT     = 1, ///< Display 'refit' in the right button of the top  row of the train/rv order window.
		DP_RIGHT_COUPLE_PREP = 2, ///< R3R (第 581 轮): display the "pair early" button of a station-targeted coupling order.

		/* WID_O_SEL_TOP_YARD (R3R) */
		DP_YARD_EMPTY       = 0, ///< R3R: no yard button (not a train station order).
		DP_YARD_DROPDOWN    = 1, ///< R3R: show the destination yard dropdown.
		DP_YARD_COUPLE      = 2, ///< R3R: show the couple group of a coupling order that targets a station.
		DP_YARD_COUPLE_DEPOT = 3, ///< R3R: show the couple side next to the couple group (coupling order that targets a depot, KI-172).
		DP_YARD_WAIT_COUPLE = 4, ///< R3R: show the temporary couple group of a waiting order (KI-225).

		/* WID_O_SEL_TOP_ROW */
		DP_ROW_LOAD        = 0, ///< Display 'load' / 'unload' / 'refit' buttons in the top row of the ship/airplane order window.
		DP_ROW_DEPOT       = 1, ///< Display 'refit' / 'service' buttons in the top row of the ship/airplane order window.
		DP_ROW_CONDITIONAL = 2, ///< Display the conditional order buttons in the top row of the ship/airplane order window.
		DP_ROW_SLOT        = 3, ///< Display the release slot buttons in the top row of the ship/airplane order window.
		DP_ROW_COUNTER     = 4, ///< Display the change counter buttons in the top row of the ship/airplane order window.
		DP_ROW_TEXT_LABEL  = 5, ///< Display the text label buttons in the top row of the ship/airplane order window.
		DP_ROW_DEPARTURES  = 6, ///< Display the row for departure via label orders in the top row of the ship/airplane order window.
		DP_ROW_EMPTY       = 7, ///< Display no buttons in the top row of the ship/airplane order window.

		/* WID_O_SEL_COND_VALUE */
		DP_COND_VALUE_NUMBER       = 0, ///< Display number widget
		DP_COND_VALUE_NUMBER_SHORT = 1, ///< Display number widget (short)
		DP_COND_VALUE_CARGO        = 2, ///< Display dropdown widget cargo types
		DP_COND_VALUE_SLOT         = 3, ///< Display dropdown widget tracerestrict slots
		DP_COND_VALUE_SLOT_GROUP   = 4, ///< Display dropdown widget tracerestrict slot groups
		DP_COND_VALUE_SCHED        = 5, ///< Display dropdown widget scheduled dispatch condition

		/* WID_O_SEL_COND_AUX */
		DP_COND_AUX_CARGO = 0, ///< Display dropdown widget cargo types
		DP_COND_TIME_DATE = 1, ///< Display dropdown for current time/date field
		DP_COND_TIMETABLE = 2, ///< Display dropdown for timetable field
		DP_COND_COUNTER = 3,   ///< Display dropdown widget counters
		DP_COND_SCHED_SELECT = 4, ///< Display dropdown for scheduled dispatch schedule selection

		/* WID_O_SEL_COND_AUX2 */
		DP_COND_AUX2_VIA = 0, ///< Display via button
		DP_COND_AUX2_SCHED_TEST = 1, ///< Display dropdown for scheduled dispatch test selection

		/* WID_O_SEL_COND_AUX3 */
		DP_COND_AUX3_STATION = 0, ///< Display station button

		/* WID_O_SEL_COND_AUX4 */
		DP_COND_AUX4_REFIT_MODE = 0, ///< Display refit mode button

		/* WID_O_SEL_BOTTOM_MIDDLE */
		DP_BOTTOM_MIDDLE_DELETE       = 0, ///< Display 'delete' in the middle button of the bottom row of the vehicle order window.
		DP_BOTTOM_MIDDLE_STOP_SHARING = 1, ///< Display 'stop sharing' in the middle button of the bottom row of the vehicle order window.

		/* WID_O_SEL_SHARED */
		DP_SHARED_LIST       = 0, ///< Display shared order list button
		DP_SHARED_VEH_GROUP  = 1, ///< Display add veh to new group button

		/* WID_O_SEL_MGMT */
		DP_MGMT_BTN          = 0, ///< Display order management button
		DP_MGMT_LIST_BTN     = 1, ///< Display order list management button
	};

	OrderHost host;                 ///< R3R: host abstraction (bound vehicle, or ownerless order list).
	int selected_order = -1;
	VehicleOrderID order_over = INVALID_VEH_ORDER_ID; ///< Order over which another order is dragged, \c INVALID_VEH_ORDER_ID if none.
	OrderPlaceObjectState goto_type = OPOS_NONE;
	bool goto_couple_mode = false; ///< The pick-station tool was started from the "Go to and couple" button.
	/** R3R (第 581 轮): the coupling order whose "提前尝试配对" button was pressed and which
	 *  now waits for the player to pick the anchor order from the list. */
	VehicleOrderID couple_prep_armed = INVALID_VEH_ORDER_ID;
	Scrollbar *vscroll = nullptr;
	bool can_do_refit = false;     ///< Vehicle chain can be refitted in depot.
	bool can_do_autorefit = false; ///< Vehicle chain can be auto-refitted.
	int query_text_widget = -1;    ///< widget which most recently called ShowQueryString
	/** R3R: sentinel values for the numeric decouple-boundary input queries. */
	enum DecoupleBoundaryQueryType : int {
		DECOUPLE_QUERY_TAIL = -10, ///< Numeric query: number of trailing segments to release.
		DECOUPLE_QUERY_HEAD = -11, ///< Numeric query: head segment to split after.
	};
	std::array<int, 4> current_aux_planes{};
	int current_value_plane = 0;
	int current_mgmt_plane = 0;
	bool drag_selected = false;    ///< Order being dragged was the selected order.
	Point drag_start_pt{};         ///< Start point for order drags.
	uint64_t drag_start_time_us{}; ///< Start time for order drags, from MicrosecondsRealtimeTicks().

	/**
	 * Return the memorised selected order.
	 * @return the memorised order if it is a valid one
	 *  else return the number of orders
	 */
	/** R3R: currently effective order list (dynamic when a vehicle is bound, host.orders otherwise). */
	OrderList *GetOrders() const { return this->host.GetOrders(); }

	/** R3R: number of orders in the currently effective list. */
	VehicleOrderID GetNumOrdersOfHost() const
	{
		const OrderList *ol = this->GetOrders();
		return ol != nullptr ? ol->GetNumOrders() : static_cast<VehicleOrderID>(0);
	}

	/**
	 * R3R: an order of the currently effective list.
	 *
	 * Identical to Vehicle::GetOrder() when a vehicle is bound (that is exactly
	 * GetEffectiveOrders()->GetOrderAt()), and the only sensible reading when the window
	 * shows an ownerless schedule.
	 */
	const Order *GetOrder(VehicleOrderID index) const
	{
		const OrderList *ol = this->GetOrders();
		return ol != nullptr ? ol->GetOrderAt(index) : nullptr;
	}

	/** R3R: company the shown schedule belongs to (control segment owner, or the schedule's recorded owner). */
	CompanyID GetOrderListCompany() const
	{
		if (this->host.veh != nullptr) return R3RGetChainControlOwner(this->host.veh);
		return this->host.company;
	}

	/** R3R: vehicle type of the shown schedule; \c VehicleType::Invalid for an ownerless one. */
	VehicleType GetVehicleType() const { return this->host.vtype; }

	/** R3R: does the shown schedule have more than one user? */
	bool IsOrderListSharedOfHost() const
	{
		const OrderList *ol = this->GetOrders();
		return ol != nullptr && ol->IsShared();
	}

	/** R3R: the vehicle commanding the shown schedule, or nullptr when it is ownerless. */
	const Vehicle *GetHostVehicle() const { return this->host.veh; }

	VehicleOrderID OrderGetSel() const
	{
		int num = this->selected_order;
		return (num >= 0 && num < this->GetNumOrdersOfHost()) ? num : this->GetNumOrdersOfHost();
	}

	/**
	 * Calculate the selected order.
	 * The calculation is based on the relative (to the window) y click position and
	 *  the position of the scrollbar.
	 *
	 * @param y Y-value of the click relative to the window origin
	 * @return The selected order if the order is valid, else return \c INVALID_VEH_ORDER_ID.
	 */
	VehicleOrderID GetOrderFromPt(int y)
	{
		int32_t sel = this->vscroll->GetScrolledRowFromWidget(y, this, WID_O_ORDER_LIST, WidgetDimensions::scaled.framerect.top);
		if (sel == INT32_MAX) return INVALID_VEH_ORDER_ID;
		/* One past the orders is the 'End of Orders' line. */
		assert(IsInsideBS(sel, 0, this->GetNumOrdersOfHost() + 1));
		return sel;
	}

	/**
	 * Determine which strings should be displayed in the conditional comparator dropdown
	 *
	 * @param order the order to evaluate
	 * @return the StringIDs to display
	 */
	static std::span<const StringID> GetComparatorStrings(const Vehicle *v, const Order *order)
	{
		if (order == nullptr) return _order_conditional_condition;
		switch (order->GetConditionVariable()) {
			case OrderConditionVariable::FreePlatforms:
			case OrderConditionVariable::CargoWaiting:
				return _order_conditional_condition_has;

			case OrderConditionVariable::CargoAcceptance:
				return _order_conditional_condition_accepts;

			case OrderConditionVariable::SlotOccupancy:
				return _order_conditional_condition_occupancy;

			case OrderConditionVariable::VehicleInSlot:
			case OrderConditionVariable::VehicleInSlotGroup:
				return v->type == VehicleType::Train ? _order_conditional_condition_is_in_slot : _order_conditional_condition_is_in_slot_non_train;

			case OrderConditionVariable::DispatchSlot: {
				const uint16_t value = order->GetConditionValue();
				switch ((OrderDispatchConditionModes)GB(value, ODCB_MODE_START, ODCB_MODE_COUNT)) {
					case ODCM_FIRST_LAST:
						return HasBit(value, ODFLCB_LAST_SLOT) ? _order_conditional_condition_dispatch_slot_last : _order_conditional_condition_dispatch_slot_first;

					case OCDM_TAG:
						return _order_conditional_condition_dispatch_slot_tag;

					case OCDM_ROUTE_ID:
						return _order_conditional_condition_dispatch_slot_route;

					default:
						return _order_conditional_condition;
				}
			}

			default:
				return _order_conditional_condition;
		}
	}

	bool InsertNewOrder(const Order &order)
	{
		return DoCommandP<Commands::InsertOrder>(this->vehicle->tile, InsertOrderCmdData(this->vehicle->index, this->OrderGetSel(), order), STR_ERROR_CAN_T_INSERT_NEW_ORDER, CommandCallback::InsertOrder);
	}

	bool ModifyOrder(VehicleOrderID sel_ord, ModifyOrderFlags mof, uint16_t data, bool error_msg = true)
	{
		return ::ModifyOrder(this->vehicle, sel_ord, mof, data, error_msg);
	}

	/**
	 * Handle the click on the goto button.
	 * @param type The variant of goto button/dropdown options.
	 */
	void OrderClick_Goto(OrderPlaceObjectState type)
	{
		assert(type > OPOS_NONE && type < OPOS_END);

		static const HighLightStyle goto_place_style[OPOS_END - 1] = {
			HT_RECT | HT_VEHICLE, // OPOS_GOTO
			HT_NONE,              // OPOS_CONDITIONAL
			HT_VEHICLE,           // OPOS_SHARE
			HT_VEHICLE,           // OPOS_INSERT_FROM_VEHICLE
			HT_RECT,              // OPOS_COND_VIA
			HT_RECT,              // OPOS_COND_STATION
			HT_NONE,              // OPOS_CONDITIONAL_RETARGET
			HT_RECT,              // OPOS_DEPARTURE_VIA
		};
		SetObjectToPlaceWnd(ANIMCURSOR_PICKSTATION, PAL_NONE, goto_place_style[type - 1], this);
		this->goto_type = type;
		this->SetWidgetDirty(WID_O_GOTO);
		this->SetWidgetDirty(WID_O_COND_AUX_VIA);
		this->SetWidgetDirty(WID_O_COND_AUX_STATION);
		this->SetWidgetDirty(WID_O_MGMT_BTN);
	}

	/**
	 * Handle the click on the full load button.
	 * @param load_type Load flag to apply. If matches existing load type, toggles to default of 'load if possible'.
	 * @param toggle If we toggle or not (used for hotkey behavior)
	 */
	void OrderClick_FullLoad(OrderLoadType load_type, bool toggle = false)
	{
		VehicleOrderID sel_ord = this->OrderGetSel();
		const Order *order = this->GetOrder(sel_ord);

		if (order == nullptr) return;

		if (toggle && order->GetLoadType() == load_type) {
			load_type = OrderLoadType::LoadIfPossible; // reset to 'default'
		}
		if (order->GetLoadType() != load_type) {
			this->ModifyOrder(sel_ord, MOF_LOAD, to_underlying(load_type));
		}

		if (load_type == OrderLoadType::CargoTypeLoad) ShowCargoTypeOrdersWindow(this->vehicle, this, sel_ord, CTOWV_LOAD);
	}

	/**
	 * Handle the click on the service.
	 * @param i The optional depot action to modify the order with.
	 */
	void OrderClick_Service(int i)
	{
		VehicleOrderID sel_ord = this->OrderGetSel();

		if (i < 0) {
			const Order *order = this->GetOrder(sel_ord);
			if (order == nullptr) return;
			i = (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service)) ? DA_ALWAYS_GO : DA_SERVICE;
		}
		this->ModifyOrder(sel_ord, MOF_DEPOT_ACTION, i);
	}

	/**
	 * Handle the click on the service in nearest depot button.
	 */
	void OrderClick_NearestDepot()
	{
		Order order;
		order.MakeGoToDepot(DepotID::Invalid(), {OrderDepotTypeFlag::PartOfOrders},
				(_settings_client.gui.new_nonstop || _settings_game.order.nonstop_only) && this->vehicle->IsGroundVehicle() ? ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS : ONSF_STOP_EVERYWHERE);
		order.SetDepotActionType(ODATFB_NEAREST_DEPOT);

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the try acquire slot button.
	 */
	void OrderClick_TryAcquireSlot()
	{
		Order order;
		order.MakeTryAcquireSlot();

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the release slot button.
	 */
	void OrderClick_ReleaseSlot()
	{
		Order order;
		order.MakeReleaseSlot();

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the release slot group button.
	 */
	void OrderClick_ReleaseSlotGroup()
	{
		Order order;
		order.MakeReleaseSlotGroup();

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the change counter button.
	 */
	void OrderClick_ChangeCounter()
	{
		Order order;
		order.MakeChangeCounter();

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the text label button.
	 */
	void OrderClick_TextLabel()
	{
		Order order;
		order.MakeLabel(OLST_TEXT);

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the decouple button.
	 */
	void OrderClick_Decouple()
	{
		Order order;
		order.MakeDecouple(ODF_DECOUPLE, 0);

		this->InsertNewOrder(order);
	}

	/**
	 * R3R: Show the segment-boundary choices for the selected decouple order.
	 *
	 * The list offers the automatic split plus the two count-based modes.
	 * Choosing either count-based mode opens a numeric input query, so the
	 * player types the segment count himself. The choice must not be derived
	 * from the consist's current segment count: more coupled-on segments can
	 * be gained (by earlier couple orders) after this order is edited and
	 * before it fires.
	 */
	void OrderClick_DecoupleBoundary()
	{
		VehicleOrderID sel_ord = this->OrderGetSel();
		const Order *order = this->GetOrder(sel_ord);
		if (order == nullptr || !order->IsType(OT_DECOUPLE)) return;

		DropDownList list;
		list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_DETAILS_AUTO, 0, false));
		list.push_back(MakeDropDownListDividerItem());
		list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_QUERY_TAIL, 1, false));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_QUERY_HEAD, 2, false));

		int selected = 0;
		switch (order->GetDecoupleBoundaryMode()) {
			case DecoupleBoundaryMode::TailSegments:
				selected = 1;
				break;

			case DecoupleBoundaryMode::HeadBoundary:
				selected = 2;
				break;

			case DecoupleBoundaryMode::Auto:
			case DecoupleBoundaryMode::End:
				break;
		}

		ShowDropDownList(this, std::move(list), selected, WID_O_REFIT_DROPDOWN, 0, DropDownOptions{}, DDSF_SHARED);
	}

	/**
	 * R3R: Apply a decouple-boundary choice picked from the drop down list.
	 *
	 * Index 0 applies the automatic split.  Index 1 ("release last N segments")
	 * and index 2 ("split after head segment N") open a numeric query in which
	 * the player types the count; the query is prefilled with the currently
	 * stored count when that mode is already active.
	 * @param index The selected list index.
	 */
	void OrderClick_DecoupleBoundarySelected(int index)
	{
		VehicleOrderID sel_ord = this->OrderGetSel();
		const Order *order = this->GetOrder(sel_ord);
		if (order == nullptr || !order->IsType(OT_DECOUPLE)) return;

		if (index <= 0) {
			if (order->GetDecoupleBoundaryMode() == DecoupleBoundaryMode::Auto) return;
			this->ModifyOrder(sel_ord, MOF_DECOUPLE_BOUNDARY, (uint16_t)static_cast<uint8_t>(DecoupleBoundaryMode::Auto) << 8);
			return;
		}

		const bool head = (index >= 2);
		const DecoupleBoundaryMode mode = head ? DecoupleBoundaryMode::HeadBoundary : DecoupleBoundaryMode::TailSegments;

		/* Prefill with the stored value when this mode is already active, or with
		 * the smallest meaningful one when switching modes. A stored explicit 0
		 * is shown as 1 (it always behaved as the nearest boundary). */
		uint cur = 1;
		if (order->GetDecoupleBoundaryMode() == mode) cur = order->GetDecoupleBoundaryValue();

		this->query_text_widget = head ? DECOUPLE_QUERY_HEAD : DECOUPLE_QUERY_TAIL;
		ShowQueryString(GetString(STR_JUST_INT, cur),
				head ? STR_ORDER_DECOUPLE_HEAD_VALUE_CAPTION : STR_ORDER_DECOUPLE_TAIL_VALUE_CAPTION,
				2, this, CS_NUMERAL, {});
	}

	/**
	 * Handle the click on the go to couple button.
	 */
	void OrderClick_GoToCouple()
	{
		/* The consist to couple onto is located at a station: pick one. */
		this->goto_couple_mode = true;
		this->OrderClick_Goto(OPOS_GOTO);
	}

	/**
	 * Handle the click on the wait for couple button.
	 */
	void OrderClick_WaitCouple()
	{
		Order order;
		order.MakeWaitCouple();

		this->InsertNewOrder(order);
	}

	/**
	 * Handle the click on the unload button.
	 * @param unload_type Unload flag to apply. If matches existing unload type, toggles to default of 'unload if possible'.
	 * @param toggle If we toggle or not (used for hotkey behavior)
	 */
	void OrderClick_Unload(OrderUnloadType unload_type, bool toggle = false)
	{
		VehicleOrderID sel_ord = this->OrderGetSel();
		const Order *order = this->GetOrder(sel_ord);

		if (order == nullptr) return;

		if (toggle && order->GetUnloadType() == unload_type) {
			unload_type = OrderUnloadType::UnloadIfPossible;
		}
		if (order->GetUnloadType() == unload_type && unload_type != OrderUnloadType::CargoTypeUnload) return; // If we still match, do nothing

		if (order->GetUnloadType() != unload_type) {
			this->ModifyOrder(sel_ord, MOF_UNLOAD, to_underlying(unload_type));
		}

		if (unload_type == OrderUnloadType::Transfer || unload_type == OrderUnloadType::Unload) {
			/* Transfer and unload orders with leave empty as default */
			this->ModifyOrder(sel_ord, MOF_LOAD, to_underlying(OrderLoadType::NoLoad), false);
			this->SetWidgetDirty(WID_O_FULL_LOAD);
		} else if (unload_type == OrderUnloadType::CargoTypeUnload) {
			ShowCargoTypeOrdersWindow(this->vehicle, this, sel_ord, CTOWV_UNLOAD);
		}
	}

	/**
	 * Handle the click on the nonstop button.
	 * @param non_stop what non-stop type to use; -1 to use the 'next' one, -2 to toggle the via state.
	 */
	void OrderClick_Nonstop(int non_stop)
	{
		if (!this->vehicle->IsGroundVehicle()) return;

		VehicleOrderID sel_ord = this->OrderGetSel();
		const Order *order = this->GetOrder(sel_ord);

		if (order == nullptr || order->GetNonStopType() == non_stop) return;

		/* Keypress if negative, so 'toggle' to the next */
		if (non_stop == -1) {
			non_stop = order->GetNonStopType() ^ ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS;
		} else if (non_stop == -2) {
			if (!order->IsType(OT_GOTO_STATION)) return;
			non_stop = order->GetNonStopType() ^ ONSF_NO_STOP_AT_DESTINATION_STATION;
		}

		this->SetWidgetDirty(WID_O_NON_STOP);
		this->ModifyOrder(sel_ord, MOF_NON_STOP, non_stop);
	}

	/**
	 * Handle the click on the skip button.
	 * If ctrl is pressed, skip to selected order, else skip to current order + 1
	 */
	void OrderClick_Skip()
	{
		/* Don't skip when there's nothing to skip */
		if (_ctrl_pressed && this->vehicle->cur_implicit_order_index == this->OrderGetSel()) return;
		if (this->GetNumOrdersOfHost() <= 1) return;

		Command<Commands::SkipToOrder>::Post(_ctrl_pressed ? STR_ERROR_CAN_T_SKIP_TO_ORDER : STR_ERROR_CAN_T_SKIP_ORDER,
				this->vehicle->tile, this->vehicle->index, _ctrl_pressed ? this->OrderGetSel() : ((this->vehicle->cur_implicit_order_index + 1) % this->GetNumOrdersOfHost()));
	}

	/**
	 * R3R: Handle the click on the skip-back button.
	 * Skips back to the order before the current one (wrapping around at the first order).
	 */
	void OrderClick_SkipBack()
	{
		const VehicleOrderID count = this->GetNumOrdersOfHost();
		if (count <= 1) return;
		const VehicleOrderID current = this->vehicle->cur_implicit_order_index;
		const VehicleOrderID previous = (current == 0) ? static_cast<VehicleOrderID>(count - 1)
			: (current < count ? static_cast<VehicleOrderID>(current - 1) : static_cast<VehicleOrderID>(count - 1));

		Command<Commands::SkipToOrder>::Post(STR_ERROR_CAN_T_SKIP_ORDER, this->vehicle->tile, this->vehicle->index, previous);
	}

	/**
	 * Handle the click on the delete button.
	 */
	void OrderClick_Delete()
	{
		/* When networking, move one order lower */
		int selected = this->selected_order + (int)_networking;

		if (Command<Commands::DeleteOrder>::Post(STR_ERROR_CAN_T_DELETE_THIS_ORDER, this->vehicle->tile, this->vehicle->index, this->OrderGetSel())) {
			this->selected_order = selected >= this->GetNumOrdersOfHost() ? -1 : selected;
			this->UpdateButtonState();
		}
	}

	/**
	 * Handle the click on the 'stop sharing' button.
	 * If 'End of Shared Orders' isn't selected, do nothing. If Ctrl is pressed, call OrderClick_Delete and exit.
	 * To stop sharing this vehicle order list, we copy the orders of a vehicle that share this order list. That way we
	 * exit the group of shared vehicles while keeping the same order list.
	 */
	void OrderClick_StopSharing()
	{
		/* Don't try to stop sharing orders if 'End of Shared Orders' isn't selected. */
		if (!this->vehicle->IsOrderListShared() || this->selected_order != this->GetNumOrdersOfHost()) return;
		/* If Ctrl is pressed, delete the order list as if we clicked the 'Delete' button. */
		if (_ctrl_pressed) {
			this->OrderClick_Delete();
			return;
		}

		/* Get another vehicle that share orders with this vehicle. */
		Vehicle *other_shared = (this->vehicle->FirstShared() == this->vehicle) ? this->vehicle->NextShared() : this->vehicle->PreviousShared();
		/* Copy the order list of the other vehicle. */
		if (Command<Commands::CloneOrder>::Post(STR_ERROR_CAN_T_STOP_SHARING_ORDER_LIST, this->vehicle->tile, CO_COPY, this->vehicle->index, other_shared->index)) {
			this->UpdateButtonState();
		}
	}

	/**
	 * R3R (第 629 轮, KI-863): click on the end-row schedule action button.
	 *  - assigned schedule (`IsR3RFollower()`): exit it and return to the own schedule;
	 *  - own schedule: open the schedule pool to manually assign a schedule to this train.
	 */
	void OrderClick_R3RScheduleAction()
	{
		if (this->vehicle == nullptr || this->vehicle->type != VehicleType::Train) return;
		if (this->selected_order != this->GetNumOrdersOfHost()) return;
		const Vehicle *const r3r_head = this->vehicle->First();
		if (r3r_head == nullptr || !r3r_head->IsFrontEngine()) return;
		const Train *const r3r_control = R3RGetChainControlSegmentOf(r3r_head);
		if (r3r_control != nullptr && r3r_control->r3r_assigned_orders != nullptr) {
			/* R3R (第 654 轮, C-3): 只清控制段的分配得排程，不拆借用得层。 */
			Command<Commands::ExitR3RSchedule>::Post(STR_ERROR_CAN_T_DO_THIS, r3r_head->index.base());
		} else {
			/* R3R (第 654 轮, C-1=a): 弹出排程选择器（本公司排程/无主排程/别家公开排程）。 */
			ShowR3RScheduleAssignToTrainWindow(R3RGetChainControlOwner(r3r_head), r3r_head->index);
		}
		this->UpdateButtonState();
	}

	/**
	 * Handle the click on the refit button.
	 * If ctrl is pressed, cancel refitting, else show the refit window.
	 * @param i Selected refit command.
	 * @param auto_refit Select refit for auto-refitting.
	 */
	void OrderClick_Refit(int i, bool auto_refit)
	{
		if (_ctrl_pressed) {
			/* Cancel refitting */
			Command<Commands::OrderRefit>::Post(this->vehicle->tile, this->vehicle->index, this->OrderGetSel(), CARGO_NO_REFIT);
		} else {
			if (i == 1) { // Auto-refit to available cargo type.
				Command<Commands::OrderRefit>::Post(this->vehicle->tile, this->vehicle->index, this->OrderGetSel(), CARGO_AUTO_REFIT);
			} else {
				ShowVehicleRefitWindow(this->vehicle, this->OrderGetSel(), this, auto_refit);
			}
		}
	}

	void OrderClick_RefitHotkey()
	{
		if (this->IsWidgetActiveInLayout(WID_O_REFIT)) {
			this->OrderClick_Refit(0, false);
		} else if (this->IsWidgetActiveInLayout(WID_O_REFIT_DROPDOWN)) {
			this->OrderClick_Refit(0, true);
		}
	}

	void OrderClick_DuplicateHotkey()
	{
		VehicleOrderID sel = this->OrderGetSel();
		if (this->GetOrder(sel) != nullptr) {
			Command<Commands::DuplicateOrder>::Post(STR_ERROR_CAN_T_INSERT_NEW_ORDER, this->vehicle->tile, this->vehicle->index, sel);
		}
	}

	void OrderClick_RetargetJumpHotkey()
	{
		VehicleOrderID sel = this->OrderGetSel();
		const Order *order = this->GetOrder(sel);
		if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
			this->OrderClick_Goto(OPOS_CONDITIONAL_RETARGET);
		}
	}

	/**
	 * Handle the click on the reverse order list button.
	 */
	void OrderClick_ReverseOrderList(ReverseOrderOperation subcommand)
	{
		Command<Commands::ReverseOrderList>::Post(STR_ERROR_CAN_T_MOVE_THIS_ORDER, this->vehicle->tile, this->vehicle->index, subcommand);
	}

	/** Cache auto-refittability of the vehicle chain. */
	void UpdateAutoRefitState()
	{
		this->can_do_refit = false;
		this->can_do_autorefit = false;
		for (const Vehicle *w = this->vehicle; w != nullptr; w = w->IsArticulatedCallbackVehicleType() ? w->Next() : nullptr) {
			if (IsEngineRefittable(w->engine_type)) this->can_do_refit = true;
			if (Engine::Get(w->engine_type)->info.misc_flags.Test(EngineMiscFlag::AutoRefit)) this->can_do_autorefit = true;
		}
	}

	int GetOrderManagementPlane() const
	{
		return this->selected_order == this->GetNumOrdersOfHost() ? DP_MGMT_LIST_BTN : DP_MGMT_BTN;
	}

public:
	OrdersWindow(WindowDesc &desc, const Vehicle *v) : GeneralVehicleWindow(desc, v)
	{
		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_O_SCROLLBAR);
		if (NWidgetCore *nwid = this->GetWidget<NWidgetCore>(WID_O_DEPOT_ACTION); nwid != nullptr) {
			nwid->SetToolTip(STR_ORDER_TRAIN_DEPOT_ACTION_TOOLTIP + to_underlying(v->type));
		}
		this->GetWidget<NWidgetStacked>(WID_O_SEL_OCCUPANCY)->SetDisplayedPlane(_settings_client.gui.show_order_occupancy_by_default ? 0 : SZSP_NONE);
		this->SetWidgetLoweredState(WID_O_OCCUPANCY_TOGGLE, _settings_client.gui.show_order_occupancy_by_default);
		this->current_aux_planes.fill(SZSP_NONE);
		this->current_value_plane = DP_COND_VALUE_NUMBER;
		this->current_mgmt_plane = this->GetOrderManagementPlane();
		const CompanyID r3r_schedule_owner = R3RGetChainControlOwner(v);
		if (r3r_schedule_owner == _local_company) {
			auto setup_plane = [&](WidgetID id, int current, bool independent) {
				NWidgetStacked *sel = this->GetWidget<NWidgetStacked>(id);
				sel->independent_planes = independent;
				sel->SetDisplayedPlane(current);
			};
			for (size_t i = 0; i < this->current_aux_planes.size(); i++) {
				setup_plane((WidgetID)(WID_O_SEL_COND_AUX + i), this->current_aux_planes[i], true);
			}
			setup_plane(WID_O_SEL_COND_VALUE, this->current_value_plane, true);
			setup_plane(WID_O_SEL_MGMT, this->current_mgmt_plane, false);
		}
		this->FinishInitNested(v->index);

		this->owner = r3r_schedule_owner;

		/* R3R: stage 1 -- fill the host abstraction. When a vehicle is bound its
		 * order list is left null on purpose: GetOrders() queries the effective
		 * list dynamically so borrowed control keeps working. */
		this->host.veh = v;
		this->host.company = r3r_schedule_owner;
		this->host.vtype = v->type;

		this->UpdateAutoRefitState();

		if (_settings_client.gui.quick_goto && r3r_schedule_owner == _local_company) {
			/* If there are less than 2 station, make Go To active. */
			int station_orders = 0;
			for (const Order *order : v->Orders()) {
				if (order->IsType(OT_GOTO_STATION)) station_orders++;
			}

			if (station_orders < 2) this->OrderClick_Goto(OPOS_GOTO);
		}
		this->OnInvalidateData(VIWD_MODIFY_ORDERS);
	}

	void Close(int data = 0) override
	{
		CloseWindowById(WindowClass::VehicleCargoTypeLoadOrders, this->window_number, false);
		CloseWindowById(WindowClass::VehicleCargoTypeUnloadOrders, this->window_number, false);
		FocusWindowById(WindowClass::VehicleView, this->window_number);
		this->GeneralVehicleWindow::Close();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_O_OCCUPANCY_LIST:
				size.width = GetStringBoundingBox(GetString(STR_ORDERS_OCCUPANCY_PERCENT, GetParamMaxValue(100))).width + 10 + WidgetDimensions::unscaled.framerect.Horizontal();
				/* FALL THROUGH */

			case WID_O_SEL_OCCUPANCY:
				resize.height = GetCharacterHeight(FontSize::Normal);
				size.height = 6 * resize.height + padding.height;
				break;

			case WID_O_ORDER_LIST:
				resize.height = GetCharacterHeight(FontSize::Normal);
				size.height = 6 * resize.height + padding.height;
				break;

			case WID_O_COND_VARIABLE: {
				Dimension d = {0, 0};
				for (const auto &ocv : _order_conditional_variable) {
					if (this->vehicle->type != VehicleType::Train && ocv == OrderConditionVariable::FreePlatforms) {
						continue;
					}
					d = maxdim(d, GetStringBoundingBox(OrderStringForVariable(this->vehicle, ocv)));
				}
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_O_COND_COMPARATOR: {
				Dimension d = GetStringListBoundingBox(_order_conditional_condition);
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_O_DELETE: {
				Dimension d = maxdim(GetStringBoundingBox(STR_ORDERS_DELETE_BUTTON), GetStringBoundingBox(STR_ORDERS_DELETE_ALL_BUTTON));
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_O_OCCUPANCY_TOGGLE:
				size.width = GetStringBoundingBox(GetString(STR_ORDERS_OCCUPANCY_PERCENT, GetParamMaxValue(100))).width + 10 + WidgetDimensions::unscaled.framerect.Horizontal();
				break;

			case WID_O_TIMETABLE_VIEW: {
				Dimension d = GetStringBoundingBox(STR_ORDERS_TIMETABLE_VIEW);
				Dimension spr_d = GetSpriteSize(SPR_WARNING_SIGN);
				d.width += spr_d.width + WidgetDimensions::scaled.hsep_normal;
				d.height = std::max(d.height, spr_d.height);
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
				break;
			}

			case WID_O_SHARED_ORDER_LIST:
			case WID_O_ADD_VEH_GROUP:
				size.width = std::max(size.width, NWidgetLeaf::GetResizeBoxDimension().width);
				break;
		}
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		switch (data) {
			case VIWD_AUTOREPLACE:
				/* Autoreplace replaced the vehicle */
				this->vehicle = Vehicle::Get(this->window_number);
				[[fallthrough]];

			case VIWD_CONSIST_CHANGED:
				/* Vehicle composition was changed. */
				this->UpdateAutoRefitState();
				break;

			case VIWD_REMOVE_ALL_ORDERS:
				/* Removed / replaced all orders (after deleting / sharing) */
				if (this->selected_order == -1) break;

				this->CloseChildWindows();
				HideDropDownMenu(this);
				this->selected_order = -1;
				break;

			case VIWD_MODIFY_ORDERS:
				/* Some other order changes */
				break;

			default:
				if (gui_scope) break; // only do this once; from command scope
				this->OnOrderMove(GB(data, 0, 16), GB(data, 16, 16), 1);
				break;
		}

		this->vscroll->SetCount(this->GetNumOrdersOfHost() + 1);
		if (gui_scope) {
			this->UpdateButtonState();
			InvalidateWindowClassesData(WindowClass::VehicleCargoTypeLoadOrders, 0);
			InvalidateWindowClassesData(WindowClass::VehicleCargoTypeUnloadOrders, 0);
		}
	}

	void OnOrderMove(VehicleOrderID from, VehicleOrderID to, uint16_t count)
	{
		/* Moving an order. If one of these is INVALID_VEH_ORDER_ID, then
		 * the order is being created / removed */
		if (this->selected_order == -1) return;

		if (from == to || count == 0) return; // no need to change anything

		if (this->selected_order < from || this->selected_order >= from + count) {
			/* Moving from preceding order? */
			if (from < this->selected_order) this->selected_order -= count;
			/* Moving to   preceding order? */
			if (to <= this->selected_order) this->selected_order += count;
			return;
		}

		/* Now we are modifying the selected order */
		if (to == INVALID_VEH_ORDER_ID) {
			/* Deleting selected order */
			this->CloseChildWindows();
			HideDropDownMenu(this);
			this->selected_order = -1;
			return;
		}

		/* Moving selected order */
		this->selected_order = to;

		/* Scroll to the new order. */
		if (from == INVALID_VEH_ORDER_ID && to != INVALID_VEH_ORDER_ID && !this->vscroll->IsVisible(to)) {
			this->vscroll->ScrollTowards(to);
		}
	}

	virtual EventState OnCTRLStateChange() override
	{
		this->UpdateButtonState();
		return EventState::NotHandled;
	}

	void UpdateButtonState()
	{
		if (this->GetOrderListCompany() != _local_company) {
			this->GetWidget<NWidgetStacked>(WID_O_SEL_OCCUPANCY)->SetDisplayedPlane(IsWidgetLowered(WID_O_OCCUPANCY_TOGGLE) ? 0 : SZSP_NONE);
			return; // No buttons are displayed with competitor order windows.
		}

		bool shared_orders = this->vehicle->IsOrderListShared();
		VehicleOrderID sel = this->OrderGetSel();
		const Order *order = this->GetOrder(sel);

		/* Second row. */
		/* skip */
		this->SetWidgetDisabledState(WID_O_SKIP, this->GetNumOrdersOfHost() <= 1);
		this->SetWidgetDisabledState(WID_O_SKIP_BACK, this->GetNumOrdersOfHost() <= 1);

		/* delete / stop sharing */
		NWidgetStacked *delete_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_BOTTOM_MIDDLE);
		if (shared_orders && this->selected_order == this->GetNumOrdersOfHost()) {
			/* The 'End of Shared Orders' order is selected, show the 'stop sharing' button. */
			delete_sel->SetDisplayedPlane(DP_BOTTOM_MIDDLE_STOP_SHARING);
		} else {
			/* The 'End of Shared Orders' order isn't selected, show the 'delete' button. */
			delete_sel->SetDisplayedPlane(DP_BOTTOM_MIDDLE_DELETE);
			this->SetWidgetDisabledState(WID_O_DELETE,
				(uint)this->GetNumOrdersOfHost() + ((shared_orders || this->GetNumOrdersOfHost() != 0) ? 1 : 0) <= (uint)this->selected_order);

			/* Set the tooltip of the 'delete' button depending on whether the
			 * 'End of Orders' order or a regular order is selected. */
			NWidgetCore *nwi = this->GetWidget<NWidgetCore>(WID_O_DELETE);
			if (this->selected_order == this->GetNumOrdersOfHost()) {
				nwi->SetStringTip(STR_ORDERS_DELETE_ALL_BUTTON, STR_ORDERS_DELETE_ALL_TOOLTIP);
			} else {
				nwi->SetStringTip(STR_ORDERS_DELETE_BUTTON, STR_ORDERS_DELETE_TOOLTIP);
			}
		}

		/* R3R (第 629 轮, KI-863): end row selected on a train -> offer the R3R schedule
		 * action button: leave an assigned schedule, or manually assign a schedule. */
		if (NWidgetStacked *r3r_sched_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_R3R_SCHED_ACTION); r3r_sched_sel != nullptr) {
			const bool show_r3r_sched_action = (this->vehicle->type == VehicleType::Train &&
					this->selected_order == this->GetNumOrdersOfHost());
			r3r_sched_sel->SetDisplayedPlane(show_r3r_sched_action ? 1 : 0);
			if (show_r3r_sched_action) {
				/* R3R (第 654 轮, 五层排程模型): 「退出分配排程」只在控制段有「分配得排程」
				 * 时提供；不再以 IsR3RFollower()（把耦合借用也算进来）为判据。 */
				const Train *const r3r_control = R3RGetChainControlSegmentOf(this->vehicle->First());
				const bool r3r_assigned = (r3r_control != nullptr && r3r_control->r3r_assigned_orders != nullptr);
				if (NWidgetCore *btn = this->GetWidget<NWidgetCore>(WID_O_R3R_SCHED_ACTION); btn != nullptr) {
					btn->SetStringTip(r3r_assigned ? STR_ORDERS_R3R_EXIT_ASSIGNED_SCHEDULE : STR_ORDERS_R3R_MANUAL_ASSIGN_SCHEDULE,
							r3r_assigned ? STR_ORDERS_R3R_EXIT_ASSIGNED_TOOLTIP : STR_ORDERS_R3R_MANUAL_ASSIGN_TOOLTIP);
				}
			}
		}

		/* First row. */
		this->RaiseWidget(WID_O_FULL_LOAD);
		this->RaiseWidget(WID_O_UNLOAD);

		/* Selection widgets. */
		/* Train or road vehicle. */
		NWidgetStacked *train_row_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_ROW_GROUNDVEHICLE);
		NWidgetStacked *left_sel      = this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_LEFT);
		NWidgetStacked *middle_sel    = this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_MIDDLE);
		NWidgetStacked *right_sel     = this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_RIGHT);
		/* Ship or airplane. */
		NWidgetStacked *row_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_ROW);
		assert(row_sel != nullptr || (train_row_sel != nullptr && left_sel != nullptr && middle_sel != nullptr && right_sel != nullptr));

		/* R3R (问题 2): controls that have no meaning for the selected order type are
		 * hidden instead of only being greyed out. Hiding a slot removes it from the
		 * container layout, so the window has to be re-initialised when a slot crosses
		 * the "hidden" boundary. */
		bool layout_changed = false;
		auto set_top_plane = [&layout_changed](NWidgetStacked *sel, int plane) {
			if (sel == nullptr) return;
			const bool was_hidden = (sel->shown_plane == SZSP_NONE);
			sel->SetDisplayedPlane(plane);
			if (was_hidden != (plane == SZSP_NONE)) layout_changed = true;
		};
		/* A hidden widget is not registered in the window lookup, so the raised state
		 * of the non-stop button must only be touched while the slot is displayed. */
		NWidgetStacked *non_stop_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_NON_STOP);
		auto show_non_stop = [&](bool show) {
			set_top_plane(non_stop_sel, show ? 0 : SZSP_NONE);
			if (!show) {
				if (NWidgetCore *nwi = this->GetWidget<NWidgetCore>(WID_O_NON_STOP); nwi != nullptr) nwi->SetLowered(false);
			}
		};

		/* R3R: the extra top-row dropdown is the destination yard for rail station
		 * orders, and the coupling widgets for rail GOTO_COUPLE orders (never both).
		 * The couple side is only offered when the coupling order targets a depot:
		 * a coupling order that names a station couples onto whatever waits at that
		 * station, while a depot order is where the side the locomotive attaches to
		 * is the player's choice (KI-172). */
		if (NWidgetStacked *yard_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_YARD); yard_sel != nullptr) {
			int plane = DP_YARD_EMPTY;
			if (this->vehicle->type == VehicleType::Train && order != nullptr) {
				if (order->IsType(OT_GOTO_STATION)) {
					plane = DP_YARD_DROPDOWN;
				} else if (order->IsType(OT_GOTO_COUPLE)) {
					plane = order->GetCoupleIsDepot() ? DP_YARD_COUPLE_DEPOT : DP_YARD_COUPLE;
				} else if (order->IsType(OT_WAIT_COUPLE)) {
					/* R3R (KI-225): a waiting order may name the temporary group
					 * it offers itself to; it has no side to choose. */
					plane = DP_YARD_WAIT_COUPLE;
				}
			}
			yard_sel->SetDisplayedPlane(plane);
		}

		NWidgetStacked *aux_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_AUX);
		NWidgetStacked *aux2_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_AUX2);
		NWidgetStacked *aux3_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_AUX3);
		NWidgetStacked *aux4_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_AUX4);
		NWidgetStacked *mgmt_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_MGMT);
		mgmt_sel->SetDisplayedPlane(this->GetOrderManagementPlane());

		auto aux_plane_guard = scope_guard([&]() {
			bool reinit = false;
			auto reinit_on_plane_change = [&reinit](NWidgetStacked *sel, int &current) {
				if (current != sel->shown_plane) {
					current = sel->shown_plane;
					reinit = true;
				}
			};
			reinit_on_plane_change(aux_sel, this->current_aux_planes[0]);
			reinit_on_plane_change(aux2_sel, this->current_aux_planes[1]);
			reinit_on_plane_change(aux3_sel, this->current_aux_planes[2]);
			reinit_on_plane_change(aux4_sel, this->current_aux_planes[3]);
			reinit_on_plane_change(this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE), this->current_value_plane);

			if ((this->current_mgmt_plane == SZSP_NONE) != (mgmt_sel->shown_plane == SZSP_NONE)) {
				this->current_mgmt_plane = mgmt_sel->shown_plane;
				reinit = true;
			} else if (this->current_mgmt_plane != mgmt_sel->shown_plane) {
				this->current_mgmt_plane = mgmt_sel->shown_plane;
			}
			if (reinit) this->ReInit();
		});

		aux_sel->SetDisplayedPlane(SZSP_NONE);
		aux2_sel->SetDisplayedPlane(SZSP_NONE);
		aux3_sel->SetDisplayedPlane(SZSP_NONE);
		aux4_sel->SetDisplayedPlane(SZSP_NONE);

		if (order == nullptr) {
			if (row_sel != nullptr) {
				row_sel->SetDisplayedPlane(DP_ROW_LOAD);
			} else {
				set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
				set_top_plane(left_sel, DP_LEFT_LOAD);
				set_top_plane(middle_sel, DP_MIDDLE_UNLOAD);
				set_top_plane(right_sel, DP_RIGHT_EMPTY);
				this->DisableWidget(WID_O_NON_STOP);
				show_non_stop(false);
			}
			this->DisableWidget(WID_O_FULL_LOAD);
			this->DisableWidget(WID_O_UNLOAD);
			this->DisableWidget(WID_O_REFIT_DROPDOWN);
			this->DisableWidget(WID_O_MGMT_BTN);
		} else {
			this->SetWidgetDisabledState(WID_O_FULL_LOAD, (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) != 0); // full load
			this->SetWidgetDisabledState(WID_O_UNLOAD,    (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) != 0); // unload
			this->EnableWidget(WID_O_MGMT_BTN);

			switch (order->GetType()) {
				case OT_DECOUPLE: {
					/* R3R: decouple orders expose their segment-boundary choice on
					 * the (repurposed) refit drop-down button. Pin the top-row slot
					 * planes so the drop-down is always visible for a decouple row
					 * regardless of the previously selected order (right slot stays
					 * on its stale plane otherwise and the control disappears). */
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_EMPTY);
					} else {
						set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
						/* R3R: a decouple order has neither a load nor an unload
						 * setting, so those slots are removed instead of greyed out. */
						set_top_plane(left_sel, SZSP_NONE);
						set_top_plane(middle_sel, SZSP_NONE);
						set_top_plane(right_sel, DP_RIGHT_REFIT);
					}
					this->DisableWidget(WID_O_NON_STOP);
					show_non_stop(false);
					this->DisableWidget(WID_O_FULL_LOAD);
					this->DisableWidget(WID_O_UNLOAD);
					this->DisableWidget(WID_O_REFIT);
					this->EnableWidget(WID_O_REFIT_DROPDOWN);
					this->EnableWidget(WID_O_MGMT_BTN);
					break;
				}

				case OT_GOTO_COUPLE:
				case OT_WAIT_COUPLE:
					/* R3R: a couple order only carries a target, none of the top-row
					 * settings apply. Hide them so the couple group drop-down of the
					 * yard slot gets the whole row (and can be read at a glance). */
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_EMPTY);
					} else {
						set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
						set_top_plane(left_sel, SZSP_NONE);
						set_top_plane(middle_sel, SZSP_NONE);
						/* R3R (第 581 轮): 车站型挂接命令把右侧空槽让给「提前尝试配对」按钮
						 * （平面 2）；等待挂接命令与车库型挂接命令仍然整行留给分组下拉（D6）。 */
						const bool r3r_prep_slot = order != nullptr && order->IsType(OT_GOTO_COUPLE) &&
								!order->GetCoupleIsDepot() && this->vehicle->type == VehicleType::Train;
						set_top_plane(right_sel, r3r_prep_slot ? DP_RIGHT_COUPLE_PREP : SZSP_NONE);
					}
					this->DisableWidget(WID_O_NON_STOP);
					show_non_stop(false);
					this->DisableWidget(WID_O_FULL_LOAD);
					this->DisableWidget(WID_O_UNLOAD);
					this->DisableWidget(WID_O_REFIT_DROPDOWN);
					this->DisableWidget(WID_O_REFIT);
					this->EnableWidget(WID_O_MGMT_BTN);
					break;

				case OT_GOTO_STATION:
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_LOAD);
					} else {
						set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
						set_top_plane(left_sel, DP_LEFT_LOAD);
						set_top_plane(middle_sel, DP_MIDDLE_UNLOAD);
						set_top_plane(right_sel, DP_RIGHT_REFIT);
						show_non_stop(true);
						this->EnableWidget(WID_O_NON_STOP);
						this->SetWidgetLoweredState(WID_O_NON_STOP, order->GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS);
					}
					this->SetWidgetLoweredState(WID_O_FULL_LOAD, order->GetLoadType() == OrderLoadType::FullLoadAny);
					this->SetWidgetLoweredState(WID_O_UNLOAD, order->GetUnloadType() == OrderUnloadType::Unload);

					/* R3R (KI-575): the marker is an order-list level switch, so it
					 * is shown as a pressed toggle on every station order of the
					 * list that carries it.  A hidden widget is not registered in
					 * the window lookup (see the non-stop button above), so only
					 * touch it while the station top-row plane is displayed. */
					if (NWidgetCore *sep_btn = this->GetWidget<NWidgetCore>(WID_O_R3R_SEPARATION); sep_btn != nullptr) {
						/* 第 420 轮: 两个标记改在命令文本后用括号表达（见 OT_GOTO_STATION 的描述分支），
						 * 按钮本身不再保持按下态，避免玩家把它误读成「已选中」。 */
						sep_btn->SetLowered(false);
					}

					/* Can only do refitting when stopping at the destination and loading cargo.
					 * Also enable the button if a refit is already set to allow clearing it. */
					this->SetWidgetDisabledState(WID_O_REFIT_DROPDOWN,
							order->GetLoadType() == OrderLoadType::NoLoad || (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) ||
							((!this->can_do_refit || !this->can_do_autorefit) && !order->IsRefit()));

					break;

				case OT_GOTO_WAYPOINT:
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_LOAD);
					} else {
						set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
						set_top_plane(left_sel, DP_LEFT_REVERSE);
						/* R3R: a waypoint order cannot unload, so drop the slot. */
						set_top_plane(middle_sel, SZSP_NONE);
						set_top_plane(right_sel, DP_RIGHT_EMPTY);
						show_non_stop(true);
						this->EnableWidget(WID_O_NON_STOP);
						this->SetWidgetLoweredState(WID_O_NON_STOP, order->GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS);
						this->EnableWidget(WID_O_REVERSE);
						this->SetWidgetLoweredState(WID_O_REVERSE, order->GetWaypointFlags().Test(OrderWaypointFlag::Reverse));
					}
					this->DisableWidget(WID_O_UNLOAD);
					this->DisableWidget(WID_O_REFIT_DROPDOWN);
					break;

				case OT_GOTO_DEPOT:
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_DEPOT);
					} else {
						set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
						set_top_plane(left_sel, DP_LEFT_REFIT);
						set_top_plane(middle_sel, DP_MIDDLE_SERVICE);
						set_top_plane(right_sel, DP_RIGHT_EMPTY);
						show_non_stop(true);
						this->EnableWidget(WID_O_NON_STOP);
						this->SetWidgetLoweredState(WID_O_NON_STOP, order->GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS);
					}
						/* Disable refit button if the order is no 'always go' order.
					 * However, keep the service button enabled for refit-orders to allow clearing refits (without knowing about ctrl). */
					this->SetWidgetDisabledState(WID_O_REFIT,
							order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service) || (order->GetDepotActionType() & ODATFB_HALT) ||
							(!this->can_do_refit && !order->IsRefit()));
					break;

				case OT_CONDITIONAL: {
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_CONDITIONAL);
					} else {
						train_row_sel->SetDisplayedPlane(DP_GROUNDVEHICLE_ROW_CONDITIONAL);
					}

					OrderConditionVariable ocv = (order == nullptr) ? OrderConditionVariable::LoadPercentage : order->GetConditionVariable();
					bool is_cargo = (ocv == OrderConditionVariable::CargoAcceptance || ocv == OrderConditionVariable::CargoWaiting);
					bool is_slot_occupancy = (ocv == OrderConditionVariable::SlotOccupancy || ocv == OrderConditionVariable::VehicleInSlot);
					bool is_slot_group_occupancy = (ocv == OrderConditionVariable::VehicleInSlotGroup);
					bool is_auxiliary_cargo = (ocv == OrderConditionVariable::CargoLoadPercentage || ConditionVariableTestsCargoWaitingAmount(ocv));
					bool is_counter = (ocv == OrderConditionVariable::CounterValue);
					bool is_time_date = (ocv == OrderConditionVariable::TimeDate);
					bool is_timetable = (ocv == OrderConditionVariable::Timetable);
					bool is_sched_dispatch = (ocv == OrderConditionVariable::DispatchSlot);

					if (is_cargo) {
						if (order == nullptr || !CargoSpec::Get(order->GetConditionValue())->IsValid()) {
							this->GetWidget<NWidgetCore>(WID_O_COND_CARGO)->SetString(STR_NEWGRF_INVALID_CARGO);
						} else {
							this->GetWidget<NWidgetCore>(WID_O_COND_CARGO)->SetString(CargoSpec::Get(order->GetConditionValue())->name);
						}
						this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE)->SetDisplayedPlane(DP_COND_VALUE_CARGO);
					} else if (is_slot_occupancy) {
						TraceRestrictSlotID slot_id = (order != nullptr && TraceRestrictSlot::IsValidID(order->GetXDataLow()) ? TraceRestrictSlotID(order->GetXDataLow()) : INVALID_TRACE_RESTRICT_SLOT_ID);

						this->GetWidget<NWidgetCore>(WID_O_COND_SLOT)->SetString((slot_id != INVALID_TRACE_RESTRICT_SLOT_ID) ? STR_TRACE_RESTRICT_SLOT_NAME : STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
						this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE)->SetDisplayedPlane(DP_COND_VALUE_SLOT);
					} else if (is_slot_group_occupancy) {
						TraceRestrictSlotGroupID slot_group_id = (order != nullptr && TraceRestrictSlotGroup::IsValidID(order->GetXDataLow()) ? TraceRestrictSlotGroupID(order->GetXDataLow()) : INVALID_TRACE_RESTRICT_SLOT_GROUP);

						this->GetWidget<NWidgetCore>(WID_O_COND_SLOT_GROUP)->SetString((slot_group_id != INVALID_TRACE_RESTRICT_SLOT_GROUP) ? STR_TRACE_RESTRICT_SLOT_GROUP_NAME : STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
						this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE)->SetDisplayedPlane(DP_COND_VALUE_SLOT_GROUP);
					} else if (is_sched_dispatch) {
						this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE)->SetDisplayedPlane(DP_COND_VALUE_SCHED);
						OrderDispatchConditionModes mode = ODCM_FIRST_LAST;
						if (order != nullptr) mode = (OrderDispatchConditionModes)GB(order->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT);
						this->SetWidgetDisabledState(WID_O_COND_SCHED_VALUE, mode != OCDM_TAG && mode != OCDM_ROUTE_ID);
					} else if (ConditionVariableTestsCargoWaitingAmount(ocv)) {
						this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE)->SetDisplayedPlane(DP_COND_VALUE_NUMBER_SHORT);
					} else {
						this->GetWidget<NWidgetStacked>(WID_O_SEL_COND_VALUE)->SetDisplayedPlane(DP_COND_VALUE_NUMBER);
					}

					if (is_auxiliary_cargo) {
						if (order == nullptr || !CargoSpec::Get(order->GetConditionValue())->IsValid()) {
							this->GetWidget<NWidgetCore>(WID_O_COND_AUX_CARGO)->SetString(STR_NEWGRF_INVALID_CARGO);
						} else {
							this->GetWidget<NWidgetCore>(WID_O_COND_AUX_CARGO)->SetString(CargoSpec::Get(order->GetConditionValue())->name);
						}
						aux_sel->SetDisplayedPlane(DP_COND_AUX_CARGO);
					} else if (is_counter) {
						TraceRestrictCounterID ctr_id = (order != nullptr && TraceRestrictCounter::IsValidID(order->GetXDataHigh()) ? TraceRestrictCounterID(order->GetXDataHigh()) : INVALID_TRACE_RESTRICT_COUNTER_ID);

						this->GetWidget<NWidgetCore>(WID_O_COND_COUNTER)->SetString((ctr_id != INVALID_TRACE_RESTRICT_COUNTER_ID) ? STR_TRACE_RESTRICT_COUNTER_NAME : STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
						aux_sel->SetDisplayedPlane(DP_COND_COUNTER);
					} else if (is_time_date) {
						this->GetWidget<NWidgetCore>(WID_O_COND_TIME_DATE)->SetString(STR_TRACE_RESTRICT_TIME_MINUTE_ITEM + order->GetConditionValue());
						aux_sel->SetDisplayedPlane(DP_COND_TIME_DATE);
					} else if (is_timetable) {
						this->GetWidget<NWidgetCore>(WID_O_COND_TIMETABLE)->SetString(STR_TRACE_RESTRICT_TIMETABLE_LATENESS + order->GetConditionValue());
						aux_sel->SetDisplayedPlane(DP_COND_TIMETABLE);
					} else if (is_sched_dispatch) {
						aux_sel->SetDisplayedPlane(DP_COND_SCHED_SELECT);
					} else {
						aux_sel->SetDisplayedPlane(SZSP_NONE);
					}

					if (ConditionVariableTestsCargoWaitingAmount(ocv)) {
						aux2_sel->SetDisplayedPlane(DP_COND_AUX2_VIA);
					} else if (is_sched_dispatch) {
						this->GetWidget<NWidgetCore>(WID_O_COND_SCHED_TEST)->SetString(STR_TRACE_RESTRICT_DISPATCH_SLOT_SHORT_NEXT + GB(order->GetConditionValue(), ODCB_SRC_START, ODCB_SRC_COUNT));
						aux2_sel->SetDisplayedPlane(DP_COND_AUX2_SCHED_TEST);
					} else {
						aux2_sel->SetDisplayedPlane(SZSP_NONE);
					}

					if (ConditionVariableHasStationID(ocv)) {
						aux3_sel->SetDisplayedPlane(DP_COND_AUX3_STATION);
					} else {
						aux3_sel->SetDisplayedPlane(SZSP_NONE);
					}

					if (ocv == OrderConditionVariable::CargoWaitingAmountPercentage) {
						aux4_sel->SetDisplayedPlane(DP_COND_AUX4_REFIT_MODE);
						this->SetWidgetLoweredState(WID_O_COND_AUX_REFIT_MODE, HasBit(order->GetXData2(), 16));
					} else {
						aux4_sel->SetDisplayedPlane(SZSP_NONE);
					}

					/* Set the strings for the dropdown boxes. */
					this->GetWidget<NWidgetCore>(WID_O_COND_VARIABLE)->SetString(OrderStringForVariable(this->vehicle, ocv));
					this->GetWidget<NWidgetCore>(WID_O_COND_COMPARATOR)->SetString(GetComparatorStrings(this->vehicle, order)[to_underlying(order->GetConditionComparator())]);
					this->GetWidget<NWidgetCore>(WID_O_COND_VALUE)->SetString((ocv == OrderConditionVariable::TimeDate && order->GetConditionValue() == TRTDVF_HOUR_MINUTE) ? STR_JUST_TIME_HHMM : STR_JUST_COMMA);
					this->SetWidgetDisabledState(WID_O_COND_COMPARATOR, ocv == OrderConditionVariable::Unconditionally || ocv == OrderConditionVariable::Percent);
					this->SetWidgetDisabledState(WID_O_COND_VALUE, ocv == OrderConditionVariable::DrivingBackwards || ocv == OrderConditionVariable::RequiresService || ocv == OrderConditionVariable::Unconditionally);
					break;
				}

				case OT_SLOT: {
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_SLOT);
					} else {
						train_row_sel->SetDisplayedPlane(DP_GROUNDVEHICLE_ROW_SLOT);
					}

					NWidgetCore *slot_widget = this->GetWidget<NWidgetCore>(WID_O_SLOT);
					slot_widget->SetToolTip((order != nullptr && order->GetSlotSubType() == OSST_RELEASE) ? STR_ORDER_RELEASE_SLOT_TOOLTIP : STR_ORDER_TRY_ACQUIRE_SLOT_TOOLTIP);
					break;
				}

				case OT_SLOT_GROUP: {
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_SLOT);
					} else {
						train_row_sel->SetDisplayedPlane(DP_GROUNDVEHICLE_ROW_SLOT);
					}

					NWidgetCore *slot_widget = this->GetWidget<NWidgetCore>(WID_O_SLOT);
					slot_widget->SetToolTip(STR_ORDER_RELEASE_SLOT_GROUP_TOOLTIP);
					break;
				}

				case OT_COUNTER: {
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_COUNTER);
					} else {
						train_row_sel->SetDisplayedPlane(DP_GROUNDVEHICLE_ROW_COUNTER);
					}

					TraceRestrictCounterID ctr_id = (order != nullptr && TraceRestrictCounter::IsValidID(order->GetDestination().base()) ? order->GetDestination().ToCounterID() : INVALID_TRACE_RESTRICT_COUNTER_ID);

					this->GetWidget<NWidgetCore>(WID_O_CHANGE_COUNTER)->SetString((ctr_id != INVALID_TRACE_RESTRICT_COUNTER_ID) ? STR_TRACE_RESTRICT_COUNTER_NAME : STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
					break;
				}

				case OT_LABEL: {
					std::pair<int, int> sections = { DP_ROW_EMPTY, DP_GROUNDVEHICLE_ROW_EMPTY };
					if (order->GetLabelSubType() == OLST_TEXT) {
						sections = { DP_ROW_TEXT_LABEL, DP_GROUNDVEHICLE_ROW_TEXT_LABEL };
					} else if (IsDeparturesOrderLabelSubType(order->GetLabelSubType())) {
						sections = { DP_ROW_DEPARTURES, DP_GROUNDVEHICLE_ROW_DEPARTURES };
					}
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(sections.first);
					} else {
						train_row_sel->SetDisplayedPlane(sections.second);
					}
					break;
				}

				case OT_COUPLE_END:
					/* (KI-541) The closing marker of a reference block is not a
					 * command: show it like an empty row and keep every order
					 * editing control out of reach. */
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_EMPTY);
					} else {
						train_row_sel->SetDisplayedPlane(DP_GROUNDVEHICLE_ROW_EMPTY);
						this->DisableWidget(WID_O_NON_STOP);
						show_non_stop(false);
					}
					this->DisableWidget(WID_O_FULL_LOAD);
					this->DisableWidget(WID_O_UNLOAD);
					this->DisableWidget(WID_O_REFIT);
					this->DisableWidget(WID_O_REFIT_DROPDOWN);
					break;

				default: // every other order
					if (row_sel != nullptr) {
						row_sel->SetDisplayedPlane(DP_ROW_LOAD);
					} else {
						set_top_plane(train_row_sel, DP_GROUNDVEHICLE_ROW_NORMAL);
						set_top_plane(left_sel, DP_LEFT_LOAD);
						set_top_plane(middle_sel, DP_MIDDLE_UNLOAD);
						/* R3R (第 581 轮): 挂接命令的「提前尝试配对」按钮由上面的
						 * OT_GOTO_COUPLE 分支负责；其它订单类型右侧是空面板。 */
						set_top_plane(right_sel, DP_RIGHT_EMPTY);
						this->DisableWidget(WID_O_NON_STOP);
						show_non_stop(false);
					}
					this->DisableWidget(WID_O_FULL_LOAD);
					this->DisableWidget(WID_O_UNLOAD);
					this->DisableWidget(WID_O_REFIT_DROPDOWN);
					break;
			}
		}

		/* R3R (第 581 轮): 「提前尝试配对」按钮的按下态。
		 *  - 按下（armed）：正在等玩家从列表里点一条命令当锚点；
		 *  - 保持按下：这条挂接命令已经带有提前配对属性。
		 * 只在该槽位真的显示时才碰它 —— 隐藏的 widget 不在窗口查找表里。 */
		if (this->IsWidgetActiveInLayout(WID_O_COUPLE_PREP_PAIR)) {
			this->SetWidgetDisabledState(WID_O_COUPLE_PREP_PAIR, false);
			this->SetWidgetLoweredState(WID_O_COUPLE_PREP_PAIR,
					this->couple_prep_armed == sel || (order != nullptr && order->HasCouplePrepAnchor()));
		}
		if (this->IsWidgetActiveInLayout(WID_O_COUPLE_RECOUPLE_RUN)) {
			this->SetWidgetDisabledState(WID_O_COUPLE_RECOUPLE_RUN, false);
			this->SetWidgetLoweredState(WID_O_COUPLE_RECOUPLE_RUN,
					order != nullptr && order->IsType(OT_GOTO_COUPLE) && order->HasCoupleRecoupleRun());
		}

		/* R3R: the refit drop-down doubles as the segment-boundary selector of a
		 * decouple order; keep its label/tooltip in sync with the selection. */
		const Order *sel_order = this->GetOrder(this->OrderGetSel());
		if (sel_order != nullptr && sel_order->IsType(OT_DECOUPLE)) {
			this->GetWidget<NWidgetCore>(WID_O_REFIT_DROPDOWN)->SetStringTip(STR_ORDER_DECOUPLE_BOUNDARY, STR_ORDER_DECOUPLE_BOUNDARY_TOOLTIP);
		} else {
			this->GetWidget<NWidgetCore>(WID_O_REFIT_DROPDOWN)->SetStringTip(STR_ORDER_REFIT_AUTO, STR_ORDER_REFIT_AUTO_TOOLTIP);
		}

		this->GetWidget<NWidgetStacked>(WID_O_SEL_SHARED)->SetDisplayedPlane(_ctrl_pressed ? DP_SHARED_VEH_GROUP : DP_SHARED_LIST);

		/* Disable list of vehicles with the same shared orders if there is no list */
		this->SetWidgetDisabledState(WID_O_SHARED_ORDER_LIST, !(shared_orders || _settings_client.gui.enable_single_veh_shared_order_gui));

		this->GetWidget<NWidgetStacked>(WID_O_SEL_OCCUPANCY)->SetDisplayedPlane(IsWidgetLowered(WID_O_OCCUPANCY_TOGGLE) ? 0 : SZSP_NONE);

		/* R3R (问题 2): adding or removing a top-row slot changes the layout of the
		 * surrounding container, which is only recomputed on re-initialisation. */
		if (layout_changed) this->ReInit();

		this->SetDirty();
	}

	void OnPaint() override
	{
		if (this->GetOrderListCompany() != _local_company) {
			this->selected_order = -1; // Disable selection any selected row at a competitor order window.
		} else {
			this->SetWidgetLoweredState(WID_O_GOTO, this->goto_type != OPOS_NONE && this->goto_type != OPOS_COND_VIA
					&& this->goto_type != OPOS_COND_STATION && this->goto_type != OPOS_CONDITIONAL_RETARGET);
			this->SetWidgetLoweredState(WID_O_COND_AUX_VIA, this->goto_type == OPOS_COND_VIA);
			this->SetWidgetLoweredState(WID_O_COND_AUX_STATION, this->goto_type == OPOS_COND_STATION);
			this->SetWidgetLoweredState(WID_O_MGMT_BTN, this->goto_type == OPOS_CONDITIONAL_RETARGET);
		}
		this->DrawWidgets();
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_O_ORDER_LIST:
				DrawOrderListWidget(r);
				break;

			case WID_O_OCCUPANCY_LIST:
				DrawOccupancyListWidget(r);
				break;

			case WID_O_TIMETABLE_VIEW:
				DrawTimetableButtonWidget(r);
				break;
		}
	}

	void DrawOrderListWidget(const Rect &r) const
	{
		Rect ir = r.Shrink(WidgetDimensions::scaled.frametext, WidgetDimensions::scaled.framerect);
		bool rtl = _current_text_dir == TD_RTL;
		uint64_t max_value = GetParamMaxValue(this->GetNumOrdersOfHost(), 2);
		int index_column_width = GetStringBoundingBox(GetString(STR_ORDER_INDEX, max_value)).width + 2 * GetSpriteSize(rtl ? SPR_ARROW_RIGHT : SPR_ARROW_LEFT).width + WidgetDimensions::scaled.hsep_normal;
		int middle = rtl ? ir.right - index_column_width : ir.left + index_column_width;

		int y = ir.top;
		int line_height = this->GetWidget<NWidgetBase>(WID_O_ORDER_LIST)->resize_y;

		int i = this->vscroll->GetPosition();
		const Order *order = this->GetOrder(i);
		/* First draw the highlighting underground if it exists. */
		if (this->order_over != INVALID_VEH_ORDER_ID) {
			while (order != nullptr) {
				/* Don't draw anything if it extends past the end of the window. */
				if (!this->vscroll->IsVisible(i)) break;

				if (i != this->selected_order && i == this->order_over) {
					/* Highlight dragged order destination. */
					int top = (this->order_over < this->selected_order ? y : y + line_height) - WidgetDimensions::scaled.framerect.top;
					int bottom = std::min(top + 2, ir.bottom);
					top = std::max(top - 3, ir.top);
					GfxFillRect(ir.left, top, ir.right, bottom, GetColourGradient(Colours::Grey, Shade::Lightest));
					break;
				}
				y += line_height;

				i++;
				order = this->GetOrders()->GetNextNoWrap(order);
			}

			/* Reset counters for drawing the orders. */
			y = ir.top;
			i = this->vscroll->GetPosition();
			order = this->GetOrder(i);
		}

		/* Draw the orders. */
		while (order != nullptr) {
			/* Don't draw anything if it extends past the end of the window. */
			if (!this->vscroll->IsVisible(i)) break;

			/* R3R (第 581 轮): pass the order list so the "提前配对" suffixes can be drawn on
			 * the coupling order and on its anchor. */
			DrawOrderString(this->vehicle, order, i, y, i == this->selected_order, false, ir.left, middle, ir.right,
					this->vehicle->type, this->vehicle->GetEffectiveOrders(), this->GetOrderListCompany());
			y += line_height;

			i++;
			order = this->GetOrders()->GetNextNoWrap(order);
		}

		if (this->vscroll->IsVisible(i)) {
			const OrderList *const ol = this->GetOrders();
			const TextColour colour = (i == this->selected_order) ? TextColour::White : TextColour::Black;
			if (ol != nullptr && !ol->GetR3RScheduleName().empty()) {
				/* R3R (第 656 轮, 五层排程模型): 让正执行排程自己说明来源层——按
				 * GetEffectiveOrders() 的优先级解析（借用得→分配得→自有），不再做指针相等
				 * 猜测；即使分配得表与自有表恰好是同一张，也按层优先级正确标注。 */
				const std::string shared = GetString(ol->IsShared() ? STR_ORDERS_END_NAMED_SHARED : STR_ORDERS_END_NAMED_NOT_SHARED);
				const bool r3r_is_assigned = R3RScheduleDrivenIsAssigned(this->vehicle);
				const std::string origin = GetString(r3r_is_assigned ? STR_ORDERS_END_NAMED_ASSIGNED_SCHEDULE : STR_ORDERS_END_NAMED_OWN_SCHEDULE);
				DrawString(rtl ? ir.left : middle, rtl ? middle : ir.right, y,
						GetString(STR_ORDERS_END_OF_NAMED_ORDERS, ol->GetR3RScheduleName(), shared, origin), colour);
			} else {
				StringID str = this->vehicle->IsOrderListShared() ? STR_ORDERS_END_OF_SHARED_ORDERS : STR_ORDERS_END_OF_ORDERS;
				DrawString(rtl ? ir.left : middle, rtl ? middle : ir.right, y, str, colour);
			}
		}
	}

	void DrawOccupancyListWidget(const Rect &r) const
	{
		Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		int y = ir.top;
		int line_height = this->GetWidget<NWidgetBase>(WID_O_ORDER_LIST)->resize_y;

		int i = this->vscroll->GetPosition();

		/* Draw the orders. */
		while (i < this->GetNumOrdersOfHost()) {
			/* Don't draw anything if it extends past the end of the window. */
			if (!this->vscroll->IsVisible(i)) break;

			const Order *order = this->GetOrder(i);

			uint8_t occupancy = order->GetOccupancy();
			if (occupancy > 0) {
				ExtendedTextColour colour;
				if (order->UseOccupancyValueForAverage()) {
					colour = (i == this->selected_order) ? TextColour::White : TextColour::Black;
				} else {
					colour = ExtendedTextColour{(i == this->selected_order) ? TextColour::Silver : TextColour::Grey, ExtendedTextColourFlag::NoShade};
				}
				DrawString(ir.left, ir.right, y, GetString(STR_ORDERS_OCCUPANCY_PERCENT, occupancy - 1), colour);
			}
			y += line_height;

			i++;
		}
	}

	void DrawTimetableButtonWidget(const Rect &r) const
	{
		const bool rtl = _current_text_dir == TD_RTL;
		bool clicked = this->GetWidget<NWidgetCore>(WID_O_TIMETABLE_VIEW)->IsLowered();
		Dimension d = GetStringBoundingBox(STR_ORDERS_TIMETABLE_VIEW);

		int left = r.left + clicked;
		int right = r.right + clicked;

		extern bool HaveTimetableWarnings(const Vehicle *v);
		if (HaveTimetableWarnings(this->vehicle)) {
			const Dimension warning_dimensions = GetSpriteSize(SPR_WARNING_SIGN);
			int spr_offset = std::max(0, ((int)(r.bottom - r.top + 1) - (int)warning_dimensions.height) / 2); // Offset for rendering the sprite vertically centered
			DrawSprite(SPR_WARNING_SIGN, 0, rtl ? right - warning_dimensions.width - 2 : left + 2, r.top + spr_offset);
			if (rtl) {
				right -= warning_dimensions.width;
			} else {
				left += warning_dimensions.width;
			}
		}
		int offset = std::max(0, ((int)(r.bottom - r.top + 1) - (int)d.height) / 2); // Offset for rendering the text vertically centered
		DrawString(left, right, r.top + offset + clicked, STR_ORDERS_TIMETABLE_VIEW, TextColour::FromString, AlignmentH::Centre);
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		switch (widget) {
			case WID_O_COND_VALUE: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
					uint value;
					switch (order->GetConditionVariable()) {
						case OrderConditionVariable::CargoLoadPercentage:
						case OrderConditionVariable::TimeDate:
							value = order->GetXData();
							break;

						case OrderConditionVariable::Timetable:
							value = order->GetXData();
							if (!_settings_client.gui.timetable_in_ticks) value /= TimetableDisplayUnitSize();
							break;

						case OrderConditionVariable::CargoWaitingAmount:
						case OrderConditionVariable::CargoWaitingAmountPercentage:
						case OrderConditionVariable::CounterValue:
							value = order->GetXDataLow();
							break;

						default:
							value = order->GetConditionValue();
							break;
					}
					if (order->GetConditionVariable() == OrderConditionVariable::MaxSpeed) value = ConvertSpeedToDisplaySpeed(value, this->vehicle->type);
					if (order->GetConditionVariable() == OrderConditionVariable::CargoWaitingAmount) value = ConvertCargoQuantityToDisplayQuantity(static_cast<CargoType>(order->GetConditionValue()), value);
					return GetString(STR_JUST_COMMA, value);
				}
				return {};
			}

			case WID_O_COND_COMPARATOR: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
					if (order->GetConditionVariable() == OrderConditionVariable::DispatchSlot) {
						return GetString(stringid, GB(order->GetConditionValue(), ODFLCB_TAG_START, ODFLCB_TAG_COUNT) + 1);
					}
					return GetString(stringid);
				}
				return {};
			}

			case WID_O_COND_SLOT:
			case WID_O_COND_SLOT_GROUP:
			case WID_O_COND_COUNTER: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
					uint32_t value = (widget == WID_O_COND_COUNTER) ? order->GetXDataHigh() : order->GetXDataLow();
					return GetString(stringid, value);
				}
				return GetString(STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
			}

			case WID_O_COND_SCHED_SELECT: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				uint schedule_index = order->GetConditionDispatchScheduleID();
				if (order != nullptr && order->IsType(OT_CONDITIONAL) && order->GetConditionVariable() == OrderConditionVariable::DispatchSlot && schedule_index != UINT16_MAX) {
					if (schedule_index < this->GetOrders()->GetScheduledDispatchScheduleCount()) {
						const DispatchSchedule &ds = this->GetOrders()->GetDispatchScheduleByIndex(schedule_index);
						if (!ds.ScheduleName().empty()) {
							return ds.ScheduleName();
						}
					}
					return GetString(STR_TIMETABLE_ASSIGN_SCHEDULE_ID, schedule_index + 1);
				} else {
					return GetString(STR_TIMETABLE_ASSIGN_SCHEDULE_NONE);
				}
			}

			case WID_O_COND_SCHED_VALUE: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
					if (order->GetConditionVariable() == OrderConditionVariable::DispatchSlot) {
						uint16_t value = order->GetConditionValue();
						switch ((OrderDispatchConditionModes)GB(value, ODCB_MODE_START, ODCB_MODE_COUNT)) {
							case OCDM_TAG:
								return GetString(STR_SCHDISPATCH_TAG_DEPARTURE, GB(order->GetConditionValue(), ODFLCB_TAG_START, ODFLCB_TAG_COUNT) + 1);

							case OCDM_ROUTE_ID: {
								uint16_t route_id = order->GetXData2Low();
								if (route_id == 0) {
									return GetString(STR_ORDER_CONDITIONAL_DISPATCH_SLOT_DEF_ROUTE);
								} else {
									uint schedule_index = order->GetConditionDispatchScheduleID();
									if (order != nullptr && order->IsType(OT_CONDITIONAL) && order->GetConditionVariable() == OrderConditionVariable::DispatchSlot && schedule_index != UINT16_MAX) {
										if (schedule_index < this->GetOrders()->GetScheduledDispatchScheduleCount()) {
											const DispatchSchedule &ds = this->GetOrders()->GetDispatchScheduleByIndex(schedule_index);
											std::string_view name = ds.GetSupplementaryName(DispatchSchedule::SupplementaryNameType::RouteID, route_id);
											if (!name.empty()) return std::string{name};
										}
									}
									return GetString(STR_TRACE_RESTRICT_VARIABLE_UNDEFINED_RED);
								}
							}

							default:
								break;
						}
					}
				}
				return {};
			}

			case WID_O_CAPTION:
				return GetString(STR_ORDERS_CAPTION, this->vehicle->index);

			case WID_O_DEPOT_ACTION: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);
				if (order == nullptr || !order->IsType(OT_GOTO_DEPOT)) return {};

				/* Select the current action selected in the dropdown. The flags don't match the dropdown so we can't just use an index. */
				if (order->GetDepotActionType() & ODATFB_SELL) {
					return GetString( STR_ORDER_DROP_SELL_DEPOT);
				} else if (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service)) {
					return GetString(STR_ORDER_DROP_SERVICE_DEPOT);
				} else if (order->GetDepotActionType() & ODATFB_HALT) {
					return GetString(STR_ORDER_DROP_HALT_DEPOT);
				} else if (order->GetDepotActionType() & ODATFB_UNBUNCH) {
					return GetString(STR_ORDER_DROP_UNBUNCH);
				} else {
					return GetString(STR_ORDER_DROP_GO_ALWAYS_DEPOT);
				}
			}

			case WID_O_R3R_YARD: { // R3R: destination yard of a rail station order
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);
				if (order == nullptr || !order->IsType(OT_GOTO_STATION)) return {};
				const Station *st = Station::GetIfValid(order->GetDestination().ToStationID());
				return R3RYardLabel(st, order->GetR3RYard());
			}

			case WID_O_COUPLE_SIDE: { // R3R: which side to attach on when coupling
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);
				if (order == nullptr || !order->IsType(OT_GOTO_COUPLE)) return {};
				/* R3R (KI-262): {STRING} wants the StringID, not the rendered text. */
				return GetString(STR_ORDER_COUPLE_SIDE_SEL, order->GetCoupleSide() == OCS_REAR ? STR_ORDER_COUPLE_SIDE_REAR : STR_ORDER_COUPLE_SIDE_FRONT);
			}

			case WID_O_COUPLE_TEMP_GROUP: { // R3R (KI-170): couple group joined while the order runs
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);
				/* R3R (KI-225): a WAIT_COUPLE order may offer itself to a group too. */
				if (order == nullptr || (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE))) return {};
				return GetString(STR_ORDER_COUPLE_TEMP_GROUP_SEL, CoupleTempGroupLabel(order));
			}

			case WID_O_OCCUPANCY_TOGGLE:
				const_cast<Vehicle *>(this->vehicle)->RecalculateOrderOccupancyAverage();
				if (this->vehicle->order_occupancy_average >= 16) {
					return GetString(STR_ORDERS_OCCUPANCY_PERCENT, this->vehicle->order_occupancy_average - 16);
				}
				return {};

			case WID_O_SLOT: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_SLOT)) {
					if (order->GetDestination() == INVALID_TRACE_RESTRICT_SLOT_ID) {
						return GetString(STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
					} else {
						return GetString(STR_TRACE_RESTRICT_SLOT_NAME, order->GetDestination().base());
					}
				} else if (order != nullptr && order->IsType(OT_SLOT_GROUP)) {
					if (order->GetDestination() == INVALID_TRACE_RESTRICT_SLOT_GROUP) {
						return GetString(STR_TRACE_RESTRICT_VARIABLE_UNDEFINED);
					} else {
						return GetString(STR_TRACE_RESTRICT_SLOT_GROUP_NAME, order->GetDestination().base());
					}
				}
				return {};
			}

			case WID_O_COUNTER_OP: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_COUNTER)) {
					return GetString(STR_TRACE_RESTRICT_COUNTER_INCREASE + order->GetCounterOperation());
				}
				return {};
			}

			case WID_O_CHANGE_COUNTER: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_COUNTER)) {
					TraceRestrictCounterID value = order->GetDestination().ToCounterID();
					return GetString(stringid, value);
				}
				return {};
			}

			case WID_O_COUNTER_VALUE: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_COUNTER)) {
					return GetString(STR_JUST_COMMA, order->GetXData());
				}
				return {};
			}

			case WID_O_DEPARTURE_VIA_TYPE: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);

				if (order != nullptr && order->IsType(OT_LABEL) && IsDeparturesOrderLabelSubType(order->GetLabelSubType())) {
					switch (order->GetLabelSubType()) {
						case OLST_DEPARTURES_VIA:
							return GetString(STR_ORDER_LABEL_DEPARTURES_SHOW_AS_VIA);

						case OLST_DEPARTURES_REMOVE_VIA:
							return GetString(STR_ORDER_LABEL_DEPARTURES_REMOVE_VIA_SHORT);

						default:
							break;
					}
				}
				return {};
			}

			default:
				return this->Window::GetWidgetString(widget, stringid);
		}
	}

	void OnClick(Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_O_ORDER_LIST: {
				if (this->goto_type == OPOS_CONDITIONAL) {
					VehicleOrderID order_id = this->GetOrderFromPt(_cursor.pos.y - this->top);
					if (order_id != INVALID_VEH_ORDER_ID) {
						Order order;
						order.MakeConditional(order_id);

						this->InsertNewOrder(order);
					}
					ResetObjectToPlace();
					break;
				}
				if (this->goto_type == OPOS_CONDITIONAL_RETARGET) {
					VehicleOrderID order_id = this->GetOrderFromPt(_cursor.pos.y - this->top);
					if (order_id != INVALID_VEH_ORDER_ID) {
						this->ModifyOrder(this->OrderGetSel(), MOF_COND_DESTINATION, order_id);
					}
					ResetObjectToPlace();
					break;
				}

				VehicleOrderID sel = this->GetOrderFromPt(pt.y);

				/* R3R (第 581 轮): 处于"挑锚点"状态时，这一击指定的是锚点命令，
				 * 不再当作选中 / 拖动处理。 */
				if (this->couple_prep_armed != INVALID_VEH_ORDER_ID) {
					const VehicleOrderID armed = this->couple_prep_armed;
					this->couple_prep_armed = INVALID_VEH_ORDER_ID;
					if (sel < this->GetNumOrdersOfHost()) {
						/* R3R (第 628 轮, KI-860): 路点不能当提前配对锚点。 */
						const Order *const anchor_order = this->GetOrder(sel);
						if (anchor_order != nullptr &&
								(anchor_order->IsType(OT_GOTO_STATION) || anchor_order->IsType(OT_GOTO_DEPOT))) {
							this->ModifyOrder(armed, MOF_COUPLE_PREP_PAIR, static_cast<uint16_t>(sel + 1));
						}
					}
					this->UpdateButtonState();
					break;
				}

				if (_ctrl_pressed && sel < this->GetNumOrdersOfHost()) {
					TileIndex xy = this->GetOrder(sel)->GetLocation(this->vehicle);
					if (xy == INVALID_TILE) xy = this->GetOrder(sel)->GetAuxiliaryLocation(_shift_pressed);
					if (xy != INVALID_TILE) ScrollMainWindowToTile(xy);
					return;
				}

				/* This order won't be selected any more, close all child windows and dropdowns */
				this->CloseChildWindows();
				HideDropDownMenu(this);

				const bool was_selected = (sel == this->selected_order);

				if (sel == INVALID_VEH_ORDER_ID || this->GetOrderListCompany() != _local_company) {
					/* Deselect clicked order */
					this->selected_order = -1;
					this->UpdateButtonState();
					return;
				} else if (sel == this->selected_order) {
					if (sel >= this->GetNumOrdersOfHost()) {
						this->UpdateButtonState();
						return;
					}

					const Order *order = this->GetOrder(sel);
					if (order == nullptr) {
						this->UpdateButtonState();
						return;
					}

					if (order->IsType(OT_LABEL) && order->GetLabelSubType() == OLST_TEXT && click_count > 1) {
						if (this->IsWidgetActiveInLayout(WID_O_TEXT_LABEL)) this->OnClick({}, WID_O_TEXT_LABEL, click_count);
						return;
					}
					/* R3R (KI-178): the stop location only exists on station orders.
					 * Cycling it for any other row type sent a doomed
					 * MOF_STOP_LOCATION command, which CmdModifyOrder rejects on its
					 * order-type whitelist -- so the player got a confusing error
					 * message and, when the row really was an OT_WAIT_COUPLE (see
					 * the decouple wait point), the click appeared to "turn" the
					 * order into "wait for coupling". Only station orders cycle. */
					if (this->vehicle->type == VehicleType::Train && order->IsType(OT_GOTO_STATION) && click_count > 1) {
						OrderStopLocation osl = static_cast<OrderStopLocation>((to_underlying(order->GetStopLocation()) + 1) % to_underlying(OrderStopLocation::End));
						if (osl == OrderStopLocation::Through && !_settings_client.gui.show_adv_load_mode_features) {
							osl = OrderStopLocation::NearEnd;
						}
						if (osl == OrderStopLocation::Through) {
							for (const Vehicle *u = this->vehicle; u != nullptr; u = u->Next()) {
								/* Passengers may not be through-loaded */
								if (u->cargo_cap > 0 && IsCargoInClass(u->cargo_type, CargoClass::Passengers)) {
									osl = OrderStopLocation::NearEnd;
									break;
								}
							}
						}
						this->ModifyOrder(sel, MOF_STOP_LOCATION, to_underlying(osl));
						return;
					}
					if (this->vehicle->type == VehicleType::Road && (order->IsType(OT_GOTO_STATION) || order->IsType(OT_GOTO_WAYPOINT)) && click_count > 1) {
						DiagDirection current = order->GetRoadVehTravelDirection();
						if (_settings_client.gui.show_adv_load_mode_features || current != DiagDirection::Invalid) {
							uint dir = (to_underlying(current) + 1) & 0xFF;
							if (dir >= to_underlying(DiagDirection::End)) dir = to_underlying(DiagDirection::Invalid);
							this->ModifyOrder(sel, MOF_RV_TRAVEL_DIR, dir);
							return;
						}
					}
				} else {
					/* Select clicked order */
					this->selected_order = sel;
					this->UpdateButtonState();
				}

				if (this->GetOrderListCompany() == _local_company) {
					/* Activate drag and drop */
					this->drag_selected = was_selected;
					this->drag_start_pt = pt;
					this->drag_start_time_us = MicrosecondsRealtimeTicks();
					SetObjectToPlaceWnd(SPR_CURSOR_MOUSE, PAL_NONE, HT_DRAG, this);
				}

				break;
			}

			case WID_O_COUPLE_PREP_PAIR: {
				/* R3R (第 581 轮): 按下 = 进入"挑一条命令当锚点"的状态；再按一次取消；
				 * 已经设置过就先清空（等同「取消提前配对」）。 */
				const VehicleOrderID sel_idx = this->OrderGetSel();
				const Order *const prep_order = this->GetOrder(sel_idx);
				if (prep_order == nullptr || !prep_order->IsType(OT_GOTO_COUPLE) || prep_order->GetCoupleIsDepot()) break;
				if (this->couple_prep_armed == sel_idx) {
					this->couple_prep_armed = INVALID_VEH_ORDER_ID;
				} else if (prep_order->HasCouplePrepAnchor()) {
					this->couple_prep_armed = INVALID_VEH_ORDER_ID;
					this->ModifyOrder(sel_idx, MOF_COUPLE_PREP_PAIR, 0);
				} else {
					this->couple_prep_armed = sel_idx;
				}
				this->UpdateButtonState();
				break;
			}

			case WID_O_COUPLE_RECOUPLE_RUN: {
				/* R3R (第 619 轮): toggle 「与被挂列车重连运行」 on a coupling order. */
				const VehicleOrderID sel_idx = this->OrderGetSel();
				const Order *const couple_order = this->GetOrder(sel_idx);
				if (couple_order == nullptr || !couple_order->IsType(OT_GOTO_COUPLE)) break;
				this->ModifyOrder(sel_idx, MOF_COUPLE_RECOUPLE_RUN, couple_order->HasCoupleRecoupleRun() ? 0 : 1);
				this->UpdateButtonState();
				break;
			}

			case WID_O_SKIP:
				this->OrderClick_Skip();
				break;

			case WID_O_SKIP_BACK:
				this->OrderClick_SkipBack();
				break;

			case WID_O_MGMT_LIST_BTN: {
				uint disabled_mask = (this->GetNumOrdersOfHost() < 2 ? 1 : 0) | (this->GetNumOrdersOfHost() < 3 ? 2 : 0);
				uint order_count = this->GetNumOrdersOfHost();
				for (uint i = 0; i < order_count; i++) {
					if (this->GetOrder(i)->IsType(OT_CONDITIONAL)) {
						disabled_mask |= 2;
						break;
					}
				}
				ShowDropDownMenu(this, _order_manage_list_dropdown, -1, widget, disabled_mask, 0, 0, DDSF_SHARED);
				break;
			}

			case WID_O_MGMT_BTN: {
				VehicleOrderID sel = this->OrderGetSel();
				const Order *order = this->GetOrder(sel);
				if (order == nullptr) break;

				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_ORDER_DUPLICATE_ORDER, 0, false));
				if (order->IsType(OT_CONDITIONAL)) list.push_back(MakeDropDownListStringItem(STR_ORDER_CHANGE_JUMP_TARGET, 1, false));

				if (this->vehicle->type == VehicleType::Train && order->IsType(OT_GOTO_STATION) && (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) == 0) {
					const OrderStopLocation osl = order->GetStopLocation();
					list.push_back(MakeDropDownListDividerItem());
					list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::NearEnd, STR_ORDER_STOP_LOCATION_NEAR_END, 0x200 + to_underlying(OrderStopLocation::NearEnd), false));
					list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::Middle, STR_ORDER_STOP_LOCATION_MIDDLE, 0x200 + to_underlying(OrderStopLocation::Middle), false));
					list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::FarEnd, STR_ORDER_STOP_LOCATION_FAR_END, 0x200 + to_underlying(OrderStopLocation::FarEnd), false));
					if (osl == OrderStopLocation::Through || _settings_client.gui.show_adv_load_mode_features) {
						bool allowed = _settings_client.gui.show_adv_load_mode_features;
						if (allowed) {
							for (const Vehicle *u = this->vehicle; u != nullptr; u = u->Next()) {
								/* Passengers may not be through-loaded */
								if (u->cargo_cap > 0 && IsCargoInClass(u->cargo_type, CargoClass::Passengers)) {
									allowed = false;
									break;
								}
							}
						}
						list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::Through, STR_ORDER_STOP_LOCATION_THROUGH, 0x200 + to_underlying(OrderStopLocation::Through), !allowed));
					}
				}

				if (this->vehicle->type == VehicleType::Road && (order->IsType(OT_GOTO_STATION) || order->IsType(OT_GOTO_WAYPOINT))) {
					const DiagDirection dir = order->GetRoadVehTravelDirection();
					if (_settings_client.gui.show_adv_load_mode_features || dir != DiagDirection::Invalid) {
						list.push_back(MakeDropDownListDividerItem());
						list.push_back(MakeDropDownListCheckedItem(dir == DiagDirection::Invalid, STR_ORDER_RV_DIR_ANY, 0x300 + to_underlying(DiagDirection::Invalid), false));
						list.push_back(MakeDropDownListCheckedItem(dir == DiagDirection::NE, STR_ORDER_RV_DIR_NE, 0x300 + to_underlying(DiagDirection::NE), false));
						list.push_back(MakeDropDownListCheckedItem(dir == DiagDirection::SE, STR_ORDER_RV_DIR_SE, 0x300 + to_underlying(DiagDirection::SE), false));
						list.push_back(MakeDropDownListCheckedItem(dir == DiagDirection::SW, STR_ORDER_RV_DIR_SW, 0x300 + to_underlying(DiagDirection::SW), false));
						list.push_back(MakeDropDownListCheckedItem(dir == DiagDirection::NW, STR_ORDER_RV_DIR_NW, 0x300 + to_underlying(DiagDirection::NW), false));
					}
				}

				if (!order->IsType(OT_IMPLICIT)) {
					list.push_back(MakeDropDownListDividerItem());
					const Colours current_colour = order->GetColour();
					list.push_back(MakeDropDownListCheckedItem(current_colour == Colours::Invalid, STR_COLOUR_DEFAULT, 0x100 + to_underlying(Colours::Invalid), false));
					auto add_colour = [&](Colours colour) {
						list.push_back(MakeDropDownListCheckedItem(current_colour == colour, STR_COLOUR_DARK_BLUE + to_underlying(colour), 0x100 + to_underlying(colour), false));
					};
					add_colour(Colours::Yellow);
					add_colour(Colours::LightBlue);
					add_colour(Colours::Green);
					add_colour(Colours::Orange);
					add_colour(Colours::Pink);
				}

				list.push_back(MakeDropDownListDividerItem());
				list.push_back(MakeDropDownListStringItem(STR_ORDER_IMPORT_ORDER_LIST_INSERT, 0x400, false));
				list.push_back(MakeDropDownListStringItem(STR_ORDER_IMPORT_ORDER_LIST_INSERT_REVERSED, 0x401, false));

				ShowDropDownList(this, std::move(list), -1, widget, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_DELETE:
				this->OrderClick_Delete();
				break;

			case WID_O_STOP_SHARING:
				this->OrderClick_StopSharing();
				break;

			case WID_O_R3R_SCHED_ACTION:
				this->OrderClick_R3RScheduleAction();
				break;

			case WID_O_NON_STOP:
				if (this->GetWidget<NWidgetLeaf>(widget)->ButtonHit(pt)) {
					this->OrderClick_Nonstop(-1);
				} else {
					const Order *o = this->GetOrder(this->OrderGetSel());
					ShowDropDownMenu(this, _order_non_stop_dropdown, o->GetNonStopType(), WID_O_NON_STOP, _settings_game.order.nonstop_only ? 5 : 0,
							o->IsType(OT_GOTO_STATION) ? 0 : (o->IsType(OT_GOTO_WAYPOINT) ? 3 : 12), 0, DDSF_SHARED);
				}
				break;

			case WID_O_GOTO:
				if (this->GetWidget<NWidgetLeaf>(widget)->ButtonHit(pt)) {
					if (this->goto_type != OPOS_NONE) {
						ResetObjectToPlace();
					} else {
						this->OrderClick_Goto(OPOS_GOTO);
					}
				} else {
					if (this->goto_type == OPOS_COND_VIA || this->goto_type == OPOS_COND_STATION) ResetObjectToPlace();
					int sel;
					switch (this->goto_type) {
						case OPOS_NONE:                 sel = -1; break;
						case OPOS_GOTO:                 sel = ODDI_GO_TO; break;
						case OPOS_CONDITIONAL:          sel = ODDI_CONDITIONAL; break;
						case OPOS_SHARE:                sel = ODDI_SHARE; break;
						case OPOS_INSERT_FROM_VEHICLE:  sel = ODDI_INSERT_FROM_VEHICLE; break;
						case OPOS_CONDITIONAL_RETARGET: sel = -1; break;
						case OPOS_DEPARTURE_VIA:        sel = ODDI_LABEL_DEPARTURES_VIA; break;
						default: NOT_REACHED();
					}
					DropDownList list;
					list.push_back(MakeDropDownListStringItem(STR_ORDER_GO_TO, ODDI_GO_TO, false));
					list.push_back(MakeDropDownListStringItem((this->vehicle->type == VehicleType::Aircraft) ? STR_ORDER_GO_TO_NEAREST_HANGAR : STR_ORDER_GO_TO_NEAREST_DEPOT, ODDI_GO_TO_NEAREST_DEPOT, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_CONDITIONAL, ODDI_CONDITIONAL, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_SHARE, ODDI_SHARE, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_INSERT_FROM_VEHICLE, ODDI_INSERT_FROM_VEHICLE, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_TRY_ACQUIRE_SLOT_BUTTON, ODDI_TRY_ACQUIRE_SLOT, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_RELEASE_SLOT_BUTTON, ODDI_RELEASE_SLOT, false));
					if (TraceRestrictSlotGroup::GetNumItems() > 0) {
						list.push_back(MakeDropDownListStringItem(STR_ORDER_RELEASE_SLOT_GROUP_BUTTON, ODDI_RELEASE_SLOT_GROUP, false));
					}
					if (_settings_client.gui.show_adv_tracerestrict_features) {
						list.push_back(MakeDropDownListStringItem(STR_ORDER_CHANGE_COUNTER_BUTTON, ODDI_CHANGE_COUNTER, false));
					}
				list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_TEXT_BUTTON, ODDI_LABEL_TEXT, false));
				list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_DEPARTURES_VIA_BUTTON, ODDI_LABEL_DEPARTURES_VIA, false));
				if (this->vehicle->type == VehicleType::Train) {
					list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_BUTTON, ODDI_DECOUPLE, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_GO_TO_COUPLE_BUTTON, ODDI_GOTO_COUPLE, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_WAIT_COUPLE_BUTTON, ODDI_WAIT_COUPLE, false));
				}

				ShowDropDownList(this, std::move(list), sel, WID_O_GOTO, 0, DropDownOptions{}, DDSF_SHARED);
				}
				break;

			case WID_O_FULL_LOAD:
				if (this->GetWidget<NWidgetLeaf>(widget)->ButtonHit(pt)) {
					this->OrderClick_FullLoad(OrderLoadType::FullLoadAny, true);
				} else {
					ShowDropDownMenu(this, _order_full_load_dropdown, to_underlying(this->GetOrder(this->OrderGetSel())->GetLoadType()), WID_O_FULL_LOAD, 0, 0x22 /* 010 0010 */, 0, DDSF_SHARED);
				}
				break;

			case WID_O_UNLOAD:
				if (this->GetWidget<NWidgetLeaf>(widget)->ButtonHit(pt)) {
					this->OrderClick_Unload(OrderUnloadType::Unload, true);
				} else {
					ShowDropDownMenu(this, _order_unload_dropdown, to_underlying(this->GetOrder(this->OrderGetSel())->GetUnloadType()), WID_O_UNLOAD, 0, 0x08 /* 00 1000 */, 0, DDSF_SHARED);
				}
				break;

			case WID_O_REFIT:
				this->OrderClick_Refit(0, false);
				break;

			case WID_O_DEPOT_ACTION:
				ShowDropDownMenu(this, _order_depot_action_dropdown, DepotActionStringIndex(this->GetOrder(this->OrderGetSel())),
						WID_O_DEPOT_ACTION, 0, _settings_client.gui.show_depot_sell_gui ? 0 : (1 << DA_SELL), 0, DDSF_SHARED);
				break;

			case WID_O_R3R_YARD: { // R3R: choose the destination yard
				int selected;
				DropDownList list = R3RYardDropDownList(this->GetOrder(this->OrderGetSel()), selected);
				ShowDropDownList(this, std::move(list), selected, WID_O_R3R_YARD, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_COUPLE_SIDE: { // R3R: choose which side to attach on
				int selected;
				DropDownList list = CoupleSideDropDownList(this->GetOrder(this->OrderGetSel()), selected);
				ShowDropDownList(this, std::move(list), selected, WID_O_COUPLE_SIDE, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_COUPLE_TEMP_GROUP: { // R3R (KI-170): choose the couple group joined while the order runs
				int selected;
				DropDownList list = CoupleTempGroupDropDownList(this->GetOrder(this->OrderGetSel()), this->GetOrderListCompany(), selected);
				ShowDropDownList(this, std::move(list), selected, WID_O_COUPLE_TEMP_GROUP, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_R3R_SEPARATION: { // R3R (第 416 轮 / 第 420 轮 / 第 455 轮): order markers of a station order
				/* 第 420 轮: 主区与箭头都只展开下拉，不再在主区直接切换。
				 * 第 455 轮: 加入第三个标记「到达后停止」，三者互斥（勾一个会清另外两个），
				 * 再勾同一项即取消。
				 * 本 fork 的 DropdownWindow 用「选中值」而不是位掩码，所以勾选态
				 * 必须用 DropDownListCheckedItem 表达（值与 OnDropdownSelect 的
				 * index 一一对应：0 = 调节班次，1 = 等待分配调度，2 = 到达后停止）。 */
				const Order *sep_order = this->GetOrder(this->OrderGetSel());
				if (sep_order == nullptr || !sep_order->IsType(OT_GOTO_STATION)) break;
				DropDownList list;
				list.push_back(MakeDropDownListCheckedItem(sep_order->HasR3RStationSeparation(), STR_ORDER_R3R_SEPARATION, 0, false));
				list.push_back(MakeDropDownListCheckedItem(sep_order->HasR3RWaitDispatch(), STR_ORDER_R3R_WAIT_DISPATCH, 1, false));
				list.push_back(MakeDropDownListCheckedItem(sep_order->HasR3RStopAtStation(), STR_ORDER_R3R_STOP_AT_STATION, 2, false));
				ShowDropDownList(this, std::move(list), -1, WID_O_R3R_SEPARATION, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_REFIT_DROPDOWN: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o != nullptr && o->IsType(OT_DECOUPLE)) {
					/* R3R: the decouple-boundary drop down. */
					this->OrderClick_DecoupleBoundary();
				} else if (this->GetWidget<NWidgetLeaf>(widget)->ButtonHit(pt)) {
					this->OrderClick_Refit(0, true);
				} else {
					ShowDropDownMenu(this, _order_refit_action_dropdown, 0, WID_O_REFIT_DROPDOWN, 0, 0, 0, DDSF_SHARED);
				}
				break;
			}

			case WID_O_COND_SLOT: {
				int selected;
				const Order *order = this->GetOrder(this->OrderGetSel());
				TraceRestrictSlotID value{order->GetXDataLow()};
				DropDownList list = GetSlotDropDownList(this->GetOrderListCompany(), value, selected, this->vehicle->type, order->GetConditionVariable() == OrderConditionVariable::SlotOccupancy);
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_COND_SLOT, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_SLOT_GROUP: {
				int selected;
				const Order *order = this->GetOrder(this->OrderGetSel());
				TraceRestrictSlotGroupID value{order->GetXDataLow()};
				DropDownList list = GetSlotGroupDropDownList(this->GetOrderListCompany(), value, selected, this->vehicle->type);
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_COND_SLOT_GROUP, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_COUNTER: {
				int selected;
				TraceRestrictCounterID value{this->GetOrder(this->OrderGetSel())->GetXDataHigh()};
				DropDownList list = GetCounterDropDownList(this->GetOrderListCompany(), value, selected);
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_COND_COUNTER, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_TIME_DATE: {
				ShowDropDownMenu(this, _order_time_date_dropdown, this->GetOrder(this->OrderGetSel())->GetConditionValue(),
						WID_O_COND_TIME_DATE, _settings_game.game_time.time_in_minutes ? 0 : 7, 0, 0, DDSF_SHARED);
				break;
			}

			case WID_O_COND_TIMETABLE: {
				ShowDropDownMenu(this, _order_timetable_dropdown, this->GetOrder(this->OrderGetSel())->GetConditionValue(),
						WID_O_COND_TIMETABLE, 0, 0, 0, DDSF_SHARED);
				break;
			}

			case WID_O_COND_SCHED_SELECT: {
				int selected = this->GetOrder(this->OrderGetSel())->GetConditionDispatchScheduleID();
				if (selected == UINT16_MAX) selected = -1;

				uint count = this->GetOrders()->GetScheduledDispatchScheduleCount();
				DropDownList list;
				for (uint i = 0; i < count; ++i) {
					const DispatchSchedule &ds = this->GetOrders()->GetDispatchScheduleByIndex(i);
					if (ds.ScheduleName().empty()) {
						list.push_back(MakeDropDownListStringItem(GetString(STR_TIMETABLE_ASSIGN_SCHEDULE_ID, i + 1), i, false));
					} else {
						list.push_back(MakeDropDownListStringItem(std::string{ds.ScheduleName()}, i, false));
					}
				}
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_COND_SCHED_SELECT, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_SCHED_TEST: {
				uint16_t value = this->GetOrder(this->OrderGetSel())->GetConditionValue();
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_TRACE_RESTRICT_DISPATCH_SLOT_VEH, ODCS_VEH, false));
				list.push_back(MakeDropDownListStringItem(STR_TRACE_RESTRICT_DISPATCH_SLOT_NEXT, ODCS_NEXT, false));
				list.push_back(MakeDropDownListStringItem(STR_TRACE_RESTRICT_DISPATCH_SLOT_LAST, ODCS_LAST, false));
				ShowDropDownList(this, std::move(list), GB(value, ODCB_SRC_START, ODCB_SRC_COUNT), WID_O_COND_SCHED_TEST, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_SCHED_VALUE: {
				DropDownList list;

				const Order *order = this->GetOrder(this->OrderGetSel());
				const DispatchSchedule *ds = nullptr;
				uint16_t slot_flags = 0;
				uint schedule_index = order->GetConditionDispatchScheduleID();
				if (schedule_index < this->GetOrders()->GetScheduledDispatchScheduleCount()) {
					ds = &(this->GetOrders()->GetDispatchScheduleByIndex(schedule_index));
					for (const DispatchSlot &slot : ds->GetScheduledDispatch()) {
						slot_flags |= slot.flags;
					}
				}

				if ((OrderDispatchConditionModes)GB(order->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT) == OCDM_ROUTE_ID) {
					list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_CONDITIONAL_DISPATCH_SLOT_DEF_ROUTE), 1 << 16, false));

					if (ds != nullptr) {
						std::vector<std::pair<DispatchSlotRouteID, std::string_view>> route_names = ds->GetSortedRouteIDNames();
						for (const auto &it : route_names) {
							list.push_back(MakeDropDownListStringItem(std::string{it.second}, (1 << 16) | it.first));
						}
					}

					ShowDropDownList(this, std::move(list), (1 << 16) | order->GetXData2Low(), WID_O_COND_SCHED_VALUE, 0, DropDownOptions{}, DDSF_SHARED);
					return;
				}

				for (uint8_t tag = 0; tag < DispatchSchedule::DEPARTURE_TAG_COUNT; tag++) {
					if (HasBit(slot_flags, tag + DispatchSlot::SDSF_FIRST_TAG)) {
						int tag_cond_value = 0;
						SB(tag_cond_value, ODCB_MODE_START, ODCB_MODE_COUNT, OCDM_TAG);
						SB(tag_cond_value, ODFLCB_TAG_START, ODFLCB_TAG_COUNT, tag);
						std::string_view name;
						if (ds != nullptr) {
							name = ds->GetSupplementaryName(DispatchSchedule::SupplementaryNameType::DepartureTag, tag);
						}
						if (name.empty()) {
							list.push_back(MakeDropDownListStringItem(GetString(STR_SCHDISPATCH_TAG_DEPARTURE, tag + 1), tag_cond_value, false));
						} else {
							list.push_back(MakeDropDownListStringItem(GetString(STR_SCHDISPATCH_TAG_DEPARTURE_NAMED, tag + 1, name), tag_cond_value, false));
						}
					}
				}

				int selected = (order->GetConditionValue() & GetBitMaskSC<uint16_t>(ODFLCB_TAG_START, ODFLCB_TAG_COUNT));
				SB(selected, ODCB_MODE_START, ODCB_MODE_COUNT, OCDM_TAG);
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_COND_SCHED_VALUE, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_REVERSE: {
				VehicleOrderID sel_ord = this->OrderGetSel();
				const Order *order = this->GetOrder(sel_ord);

				if (order == nullptr) break;

				this->ModifyOrder(sel_ord, MOF_WAYPOINT_FLAGS, order->GetWaypointFlags().Flip(OrderWaypointFlag::Reverse).base());
				break;
			}

			case WID_O_COND_CARGO:
			case WID_O_COND_AUX_CARGO: {
				uint value = this->GetOrder(this->OrderGetSel())->GetConditionValue();
				DropDownList list;
				for (size_t i = 0; i < _sorted_standard_cargo_specs.size(); ++i) {
					const CargoSpec *cs = _sorted_cargo_specs[i];
					list.push_back(MakeDropDownListStringItem(cs->name, cs->Index(), false));
				}
				if (!list.empty()) ShowDropDownList(this, std::move(list), value, widget, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_AUX_VIA: {
				if (this->goto_type != OPOS_NONE) {
					ResetObjectToPlace();
				} else if (this->GetOrder(this->OrderGetSel())->HasConditionViaStation()) {
					this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_3, ORDER_NO_VIA_STATION.base());
				} else {
					this->OrderClick_Goto(OPOS_COND_VIA);
				}
				break;
			}

			case WID_O_COND_AUX_STATION: {
				if (this->goto_type != OPOS_NONE) {
					ResetObjectToPlace();
				} else {
					this->OrderClick_Goto(OPOS_COND_STATION);
				}
				break;
			}

			case WID_O_COND_AUX_REFIT_MODE: {
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_4, HasBit(this->GetOrder(this->OrderGetSel())->GetXData2(), 16) ? 0 : 1);
				break;
			}

			case WID_O_TIMETABLE_VIEW:
				ShowTimetableWindow(this->vehicle);
				break;

			case WID_O_COND_VARIABLE: {
				const OrderConditionVariable current_ocv = this->GetOrder(this->OrderGetSel())->GetConditionVariable();
				DropDownList list;
				for (const auto &ocv : _order_conditional_variable) {
					if (this->vehicle->type != VehicleType::Train && (ocv == OrderConditionVariable::FreePlatforms || ocv == OrderConditionVariable::DrivingBackwards)) {
						continue;
					}
					if (current_ocv != ocv) {
						if (ocv == OrderConditionVariable::CounterValue && !_settings_client.gui.show_adv_tracerestrict_features) {
							continue;
						}
						if ((ocv == OrderConditionVariable::DispatchSlot) && this->GetOrders()->GetScheduledDispatchScheduleCount() == 0) {
							continue;
						}
					}
					list.push_back(MakeDropDownListStringItem(OrderStringForVariable(this->vehicle, ocv), to_underlying(ocv), false));
				}
				ShowDropDownList(this, std::move(list), to_underlying(current_ocv), WID_O_COND_VARIABLE, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COND_COMPARATOR: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o->GetConditionVariable() == OrderConditionVariable::DispatchSlot) {
					DropDownList list;

					const int true_cond = ((int)OrderConditionComparator::IsTrue) << 16;
					const int false_cond = ((int)OrderConditionComparator::IsFalse) << 16;
					int first_last_value = 0;
					SB(first_last_value, ODCB_MODE_START, ODCB_MODE_COUNT, ODCM_FIRST_LAST);
					list.push_back(MakeDropDownListStringItem(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_FIRST, true_cond | first_last_value, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_NOT_FIRST, false_cond | first_last_value, false));
					SetBit(first_last_value, ODFLCB_LAST_SLOT);
					list.push_back(MakeDropDownListStringItem(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_LAST, true_cond | first_last_value, false));
					list.push_back(MakeDropDownListStringItem(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_IS_NOT_LAST, false_cond | first_last_value, false));

					const DispatchSchedule *ds = nullptr;
					uint16_t slot_flags = 0;
					uint schedule_index = o->GetConditionDispatchScheduleID();
					if (schedule_index < this->GetOrders()->GetScheduledDispatchScheduleCount()) {
						ds = &(this->GetOrders()->GetDispatchScheduleByIndex(schedule_index));
						for (const DispatchSlot &slot : ds->GetScheduledDispatch()) {
							slot_flags |= slot.flags;
						}
					}

					if ((slot_flags & GetBitMaskFL<uint16_t>(DispatchSlot::SDSF_FIRST_TAG, DispatchSlot::SDSF_LAST_TAG)) != 0) {
						int tag_cond_value = 0;
						SB(tag_cond_value, ODCB_MODE_START, ODCB_MODE_COUNT, OCDM_TAG);
						list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_HAS_TAG), true_cond | tag_cond_value, false));
						list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_DOESNT_HAVE_TAG), false_cond | tag_cond_value, false));
					}

					if (ds != nullptr && ds->HasSupplementaryNameOfType(DispatchSchedule::SupplementaryNameType::RouteID)) {
						int route_cond_value = 0;
						SB(route_cond_value, ODCB_MODE_START, ODCB_MODE_COUNT, OCDM_ROUTE_ID);
						list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_USES_ROUTE), true_cond | route_cond_value, false));
						list.push_back(MakeDropDownListStringItem(GetString(STR_ORDER_CONDITIONAL_COMPARATOR_DISPATCH_SLOT_DOESNT_USE_ROUTE), false_cond | route_cond_value, false));
					}

					uint16_t select_mask = GetBitMaskSC<uint16_t>(ODCB_MODE_START, ODCB_MODE_COUNT);
					if ((OrderDispatchConditionModes)GB(o->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT) == ODCM_FIRST_LAST) {
						SetBit(select_mask, ODFLCB_LAST_SLOT);
					}
					int selected = (((int)o->GetConditionComparator()) << 16) | (o->GetConditionValue() & select_mask);
					ShowDropDownList(this, std::move(list), selected, WID_O_COND_COMPARATOR, 0, DropDownOptions{}, DDSF_SHARED);
					break;
				}
				uint mask;
				switch (o->GetConditionVariable()) {
					case OrderConditionVariable::RequiresService:
					case OrderConditionVariable::CargoAcceptance:
					case OrderConditionVariable::CargoWaiting:
					case OrderConditionVariable::VehicleInSlotGroup:
					case OrderConditionVariable::DispatchSlot:
					case OrderConditionVariable::DrivingBackwards:
						mask = 0x3F;
						break;

					case OrderConditionVariable::VehicleInSlot:
					case OrderConditionVariable::SlotOccupancy:
						mask = 0x3C;
						break;

					case OrderConditionVariable::Timetable:
						mask = 0xC3;
						break;

					default:
						mask = 0xC0;
						break;
				}
				ShowDropDownMenu(this, GetComparatorStrings(this->vehicle, o), to_underlying(o->GetConditionComparator()), WID_O_COND_COMPARATOR, 0, mask, 0, DDSF_SHARED);
				break;
			}

			case WID_O_COND_VALUE: {
				const Order *order = this->GetOrder(this->OrderGetSel());
				uint value;
				CharSetFilter charset_filter = CS_NUMERAL;
				switch (order->GetConditionVariable()) {
					case OrderConditionVariable::CargoLoadPercentage:
					case OrderConditionVariable::TimeDate:
						value = order->GetXData();
						break;

					case OrderConditionVariable::Timetable:
						value = order->GetXData();
						if (!_settings_client.gui.timetable_in_ticks) {
							value /= TimetableDisplayUnitSize();
							charset_filter = CS_NUMERAL_DECIMAL;
						}
						break;

					case OrderConditionVariable::CargoWaitingAmount:
					case OrderConditionVariable::CargoWaitingAmountPercentage:
					case OrderConditionVariable::CounterValue:
						value = order->GetXDataLow();
						break;

					default:
						value = order->GetConditionValue();
						break;
				}
				if (order->GetConditionVariable() == OrderConditionVariable::MaxSpeed) value = ConvertSpeedToDisplaySpeed(value, this->vehicle->type);
				if (order->GetConditionVariable() == OrderConditionVariable::CargoWaitingAmount) value = ConvertCargoQuantityToDisplayQuantity(static_cast<CargoType>(order->GetConditionValue()), value);
				this->query_text_widget = widget;
				ShowQueryString(GetString(STR_JUST_INT, value), STR_ORDER_CONDITIONAL_VALUE_CAPT, (order->GetConditionVariable() == OrderConditionVariable::CargoWaitingAmount) ? 12 : 6, this, charset_filter, {});
				break;
			}

			case WID_O_SHARED_ORDER_LIST:
				ShowVehicleListWindow(this->vehicle);
				break;

			case WID_O_ADD_VEH_GROUP: {
				this->query_text_widget = WID_O_ADD_VEH_GROUP;
				ShowQueryString({}, STR_GROUP_RENAME_CAPTION, MAX_LENGTH_GROUP_NAME_CHARS, this, CS_ALPHANUMERAL, {QueryStringFlag::EnableDefault, QueryStringFlag::LengthIsInChars});
				break;
			}

			case WID_O_OCCUPANCY_TOGGLE:
				ToggleWidgetLoweredState(WID_O_OCCUPANCY_TOGGLE);
				this->UpdateButtonState();
				this->ReInit();
				break;

			case WID_O_SLOT: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o == nullptr) return;
				if (o->IsType(OT_SLOT_GROUP)) {
					int selected;
					TraceRestrictSlotGroupID value = this->GetOrder(this->OrderGetSel())->GetDestination().ToSlotGroupID();
					DropDownList list = GetSlotGroupDropDownList(this->GetOrderListCompany(), value, selected, this->vehicle->type);
					if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_SLOT, 0, DropDownOptions{}, DDSF_SHARED);
					break;
				}

				int selected;
				TraceRestrictSlotID value = this->GetOrder(this->OrderGetSel())->GetDestination().ToSlotID();
				DropDownList list = GetSlotDropDownList(this->GetOrderListCompany(), value, selected, this->vehicle->type, false);
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_SLOT, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COUNTER_OP: {
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_TRACE_RESTRICT_COUNTER_INCREASE, 0, false));
				list.push_back(MakeDropDownListStringItem(STR_TRACE_RESTRICT_COUNTER_DECREASE, 1, false));
				list.push_back(MakeDropDownListStringItem(STR_TRACE_RESTRICT_COUNTER_SET, 2, false));
				int selected = this->GetOrder(this->OrderGetSel())->GetCounterOperation();
				ShowDropDownList(this, std::move(list), selected, WID_O_COUNTER_OP, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_CHANGE_COUNTER: {
				int selected;
				TraceRestrictCounterID value = this->GetOrder(this->OrderGetSel())->GetDestination().ToCounterID();
				DropDownList list = GetCounterDropDownList(this->GetOrderListCompany(), value, selected);
				if (!list.empty()) ShowDropDownList(this, std::move(list), selected, WID_O_CHANGE_COUNTER, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_COUNTER_VALUE: {
				const Order *order = this->GetOrder(this->OrderGetSel());
				this->query_text_widget = widget;
				ShowQueryString(GetString(STR_JUST_INT, order->GetXData()), STR_TRACE_RESTRICT_VALUE_CAPTION, 10, this, CS_NUMERAL, {});
				break;
			}

			case WID_O_TEXT_LABEL: {
				const Order *order = this->GetOrder(this->OrderGetSel());
				this->query_text_widget = widget;
				ShowQueryString(order->GetLabelText(), STR_ORDER_LABEL_TEXT_CAPTION, NUM_CARGO - 1, this, CS_ALPHANUMERAL, {});
				break;
			}

			case WID_O_DEPARTURE_VIA_TYPE: {
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_DEPARTURES_SHOW_AS_VIA, OLST_DEPARTURES_VIA, false));
				list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_DEPARTURES_REMOVE_VIA, OLST_DEPARTURES_REMOVE_VIA, false));
				int selected = this->GetOrder(this->OrderGetSel())->GetLabelSubType();
				ShowDropDownList(this, std::move(list), selected, WID_O_DEPARTURE_VIA_TYPE, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}
		}
	}

	void OnQueryTextFinished(std::optional<std::string> str) override final
	{
		OnQueryTextFinished(str, {});
	}

	void OnQueryTextFinished(std::optional<std::string> str, std::optional<std::string> str2) override
	{
		if (this->query_text_widget == WID_O_COND_VALUE && str.has_value() && !str->empty()) {
			VehicleOrderID sel = this->OrderGetSel();
			auto try_value = ParseInteger<uint>(*str);
			if (!try_value.has_value()) return;
			uint value = *try_value;

			switch (this->GetOrder(sel)->GetConditionVariable()) {
				case OrderConditionVariable::MaxSpeed:
					value = Clamp(ConvertDisplaySpeedToSpeed(value, this->vehicle->type), 0, 2047);
					break;

				case OrderConditionVariable::Percent:
				case OrderConditionVariable::Reliability:
				case OrderConditionVariable::MaxReliability:
				case OrderConditionVariable::LoadPercentage:
				case OrderConditionVariable::CargoLoadPercentage:
					value = Clamp(value, 0, 100);
					break;

				case OrderConditionVariable::CargoWaitingAmount:
					value = Clamp(ConvertDisplayQuantityToCargoQuantity(static_cast<CargoType>(this->GetOrder(sel)->GetConditionValue()), value), 0, 0xFFFF);
					break;

				case OrderConditionVariable::CounterValue:
				case OrderConditionVariable::TimeDate:
				case OrderConditionVariable::CargoWaitingAmountPercentage:
					value = Clamp(value, 0, 0xFFFF);
					break;

				case OrderConditionVariable::Timetable: {
					value = Clamp(ParseTimetableDuration(*str), 0, 0xFFFF);
					break;
				}

				default:
					value = Clamp(value, 0, 2047);
					break;
			}
			this->ModifyOrder(sel, MOF_COND_VALUE, value);
		}

		if (this->query_text_widget == WID_O_COUNTER_VALUE && str.has_value() && !str->empty()) {
			auto try_value = ParseInteger<uint>(*str);
			if (!try_value.has_value()) return;

			VehicleOrderID sel = this->OrderGetSel();
			uint value = Clamp<uint>(*try_value, 0, 0xFFFF);
			this->ModifyOrder(sel, MOF_COUNTER_VALUE, value);
		}

		if (this->query_text_widget == WID_O_ADD_VEH_GROUP) {
			Command<Commands::CreateGroupFromList>::Post(STR_ERROR_GROUP_CAN_T_CREATE, VehicleListIdentifier(VehicleListType::SingleVehicle, this->vehicle->type, this->vehicle->owner, this->vehicle->index), CargoFilterCriteria::CF_ANY, str.has_value() ? *str : std::string{});
		}

		if (this->query_text_widget == WID_O_TEXT_LABEL && str.has_value()) {
			Command<Commands::ModifyOrder>::Post(STR_ERROR_CAN_T_MODIFY_THIS_ORDER, this->vehicle->tile, this->vehicle->index, this->OrderGetSel(), MOF_LABEL_TEXT, {}, {}, *str);
		}

		/* R3R: numeric input for the decouple segment boundary. The player types
		 * the count himself; it is not derived from the consist's current segment
		 * count (more segments may be coupled on by the time the order fires). */
		if ((this->query_text_widget == DECOUPLE_QUERY_TAIL || this->query_text_widget == DECOUPLE_QUERY_HEAD) && str.has_value() && !str->empty()) {
			auto try_value = ParseInteger<uint>(*str);
			if (!try_value.has_value()) return;

			VehicleOrderID sel = this->OrderGetSel();
			const Order *order = this->GetOrder(sel);
			if (order == nullptr || !order->IsType(OT_DECOUPLE)) return;

			const DecoupleBoundaryMode mode = (this->query_text_widget == DECOUPLE_QUERY_HEAD) ? DecoupleBoundaryMode::HeadBoundary : DecoupleBoundaryMode::TailSegments;
			/* R3R (2026-09-27): 输入 0 不再被改写成「自动」（那会让玩家选的
			 * 正序/倒序方向丢失，界面总是回显「解挂尾部段」）；它按显式边界的最小值
			 * 1 保存，于是标签上的 N 与实际切分位置、与玩家输入的意图三者恒等。 */
			const uint8_t value = Clamp<uint>(*try_value, 1, 63);
			if (order->GetDecoupleBoundaryMode() == mode && order->GetDecoupleBoundaryValue() == value) return;

			const uint16_t data = (uint16_t)(((uint16_t)static_cast<uint8_t>(mode) << 8) | value);
			this->ModifyOrder(sel, MOF_DECOUPLE_BOUNDARY, data);
		}

		if (!str.has_value() || str->empty()) return;

		auto create_slot_counter = [&](ModifyOrderFlags mof, bool counter) {
			using Payload = CmdPayload<Commands::ModifyOrder>;
			Payload follow_up_payload = Payload::Make(this->vehicle->index, this->OrderGetSel(), mof, {}, {}, {});
			TraceRestrictFollowUpCmdData follow_up{ BaseCommandContainer<Commands::ModifyOrder>((StringID)0, this->vehicle->tile, std::move(follow_up_payload)) };
			if (counter) {
				TraceRestrictCreateCounterCmdData data;
				data.name = std::move(*str);
				data.follow_up_cmd = std::move(follow_up);
				DoCommandP<Commands::CreateTracerestrictCounter>(data, STR_TRACE_RESTRICT_ERROR_COUNTER_CAN_T_CREATE, CommandCallback::CreateTraceRestrictCounter);
			} else {
				TraceRestrictCreateSlotCmdData data;
				data.vehtype = this->vehicle->type;
				data.parent = INVALID_TRACE_RESTRICT_SLOT_GROUP;
				data.name = std::move(*str);
				data.max_occupancy = TRACE_RESTRICT_SLOT_DEFAULT_MAX_OCCUPANCY;

				if (str2.has_value() && !str2->empty()) {
					auto try_value = ParseInteger<uint>(*str2);
					if (!try_value.has_value()) return;
					data.max_occupancy = *try_value;
				}

				data.follow_up_cmd = std::move(follow_up);
				DoCommandP<Commands::CreateTracerestrictSlot>(data, STR_TRACE_RESTRICT_ERROR_SLOT_CAN_T_CREATE, CommandCallback::CreateTraceRestrictSlot);
			}
		};
		switch (this->query_text_widget) {
			case WID_O_COND_SLOT:
				create_slot_counter(MOF_COND_VALUE, false);
				break;

			case WID_O_COND_COUNTER:
				create_slot_counter(MOF_COND_VALUE_2, true);
				break;

			case WID_O_SLOT:
				create_slot_counter(MOF_SLOT, false);
				break;

			case WID_O_CHANGE_COUNTER:
				create_slot_counter(MOF_COUNTER_ID, true);
				break;

			default:
				break;
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		switch (widget) {
			case WID_O_NON_STOP:
				this->OrderClick_Nonstop(index);
				break;

			case WID_O_FULL_LOAD:
				this->OrderClick_FullLoad(static_cast<OrderLoadType>(index));
				break;

			case WID_O_UNLOAD:
				this->OrderClick_Unload(static_cast<OrderUnloadType>(index));
				break;

			case WID_O_GOTO:
				switch (index) {
					case ODDI_GO_TO:                this->OrderClick_Goto(OPOS_GOTO); break;
					case ODDI_GO_TO_NEAREST_DEPOT:  this->OrderClick_NearestDepot(); break;
					case ODDI_CONDITIONAL:          this->OrderClick_Goto(OPOS_CONDITIONAL); break;
					case ODDI_SHARE:                this->OrderClick_Goto(OPOS_SHARE); break;
					case ODDI_INSERT_FROM_VEHICLE:  this->OrderClick_Goto(OPOS_INSERT_FROM_VEHICLE); break;
					case ODDI_TRY_ACQUIRE_SLOT:     this->OrderClick_TryAcquireSlot(); break;
					case ODDI_RELEASE_SLOT:         this->OrderClick_ReleaseSlot(); break;
					case ODDI_RELEASE_SLOT_GROUP:   this->OrderClick_ReleaseSlotGroup(); break;
					case ODDI_CHANGE_COUNTER:       this->OrderClick_ChangeCounter(); break;
					case ODDI_LABEL_TEXT:           this->OrderClick_TextLabel(); break;
					case ODDI_LABEL_DEPARTURES_VIA: this->OrderClick_Goto(OPOS_DEPARTURE_VIA); break;
					case ODDI_DECOUPLE:             this->OrderClick_Decouple(); break;
					case ODDI_GOTO_COUPLE:          this->OrderClick_GoToCouple(); break;
					case ODDI_WAIT_COUPLE:          this->OrderClick_WaitCouple(); break;
					default: NOT_REACHED();
				}
				break;

			case WID_O_DEPOT_ACTION:
				this->OrderClick_Service(index);
				break;

			case WID_O_R3R_YARD: // R3R: set the destination yard of the selected station order
				if (index >= 0 && index <= Station::R3R_MAX_YARDS) {
					this->ModifyOrder(this->OrderGetSel(), MOF_R3R_YARD, static_cast<uint16_t>(index));
				}
				break;

			case WID_O_COUPLE_SIDE: // R3R: set which side the selected GOTO_COUPLE order attaches on
				if (index >= 0 && index < OCS_END) {
					this->ModifyOrder(this->OrderGetSel(), MOF_COUPLE_SIDE, static_cast<uint16_t>(index));
				}
				break;

			case WID_O_R3R_SEPARATION: { // R3R (第 416 轮 / 第 420 轮 / 第 455 轮): the three markers are mutually exclusive
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o == nullptr || !o->IsType(OT_GOTO_STATION)) break;
				const bool has_sep = o->HasR3RStationSeparation();
				const bool has_disp = o->HasR3RWaitDispatch();
				const bool has_stop = o->HasR3RStopAtStation();
				if (index == 0) {
					const bool want = !has_sep;
					this->ModifyOrder(this->OrderGetSel(), MOF_R3R_STATION_SEPARATION, want ? 1 : 0);
					if (want && has_disp) this->ModifyOrder(this->OrderGetSel(), MOF_R3R_WAIT_DISPATCH, 0);
					if (want && has_stop) this->ModifyOrder(this->OrderGetSel(), MOF_R3R_STOP_AT_STATION, 0);
				} else if (index == 1) {
					const bool want = !has_disp;
					this->ModifyOrder(this->OrderGetSel(), MOF_R3R_WAIT_DISPATCH, want ? 1 : 0);
					if (want && has_sep) this->ModifyOrder(this->OrderGetSel(), MOF_R3R_STATION_SEPARATION, 0);
					if (want && has_stop) this->ModifyOrder(this->OrderGetSel(), MOF_R3R_STOP_AT_STATION, 0);
				} else if (index == 2) {
					const bool want = !has_stop;
					this->ModifyOrder(this->OrderGetSel(), MOF_R3R_STOP_AT_STATION, want ? 1 : 0);
					if (want && has_sep) this->ModifyOrder(this->OrderGetSel(), MOF_R3R_STATION_SEPARATION, 0);
					if (want && has_disp) this->ModifyOrder(this->OrderGetSel(), MOF_R3R_WAIT_DISPATCH, 0);
				}
				break;
			}

			case WID_O_COUPLE_TEMP_GROUP: // R3R (KI-170): set the couple group joined while the selected GOTO_COUPLE order runs
				if (index >= 0) {
					this->ModifyOrder(this->OrderGetSel(), MOF_COUPLE_TEMP_GROUP, static_cast<uint16_t>(index));
				}
				break;

			case WID_O_REFIT_DROPDOWN: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o != nullptr && o->IsType(OT_DECOUPLE)) {
					/* R3R: a decouple-boundary choice was picked. */
					this->OrderClick_DecoupleBoundarySelected(index);
				} else {
					this->OrderClick_Refit(index, true);
				}
				break;
			}

			case WID_O_COND_VARIABLE:
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VARIABLE, index);
				break;

			case WID_O_COND_COMPARATOR: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o == nullptr) return;
				if (o->GetConditionVariable() == OrderConditionVariable::DispatchSlot) {
					this->ModifyOrder(this->OrderGetSel(), MOF_COND_COMPARATOR, index >> 16);

					const uint16_t old_value = o->GetConditionValue();

					const OrderDispatchConditionModes old_mode = (OrderDispatchConditionModes)GB(old_value, ODCB_MODE_START, ODCB_MODE_COUNT);
					const OrderDispatchConditionModes new_mode = (OrderDispatchConditionModes)GB(index, ODCB_MODE_START, ODCB_MODE_COUNT);

					if (old_mode == new_mode && new_mode != ODCM_FIRST_LAST) {
						/* No MOF_COND_VALUE required */
						break;
					}

					uint16_t new_value = (old_value & GetBitMaskSC<uint16_t>(ODCB_SRC_START, ODCB_SRC_COUNT)) | (index & 0xFFFF);

					if (old_mode != new_mode && new_mode == OCDM_TAG) {
						const DispatchSchedule *ds = nullptr;
						uint16_t slot_flags = 0;
						uint schedule_index = o->GetConditionDispatchScheduleID();
						if (schedule_index < this->GetOrders()->GetScheduledDispatchScheduleCount()) {
							ds = &(this->GetOrders()->GetDispatchScheduleByIndex(schedule_index));
							for (const DispatchSlot &slot : ds->GetScheduledDispatch()) {
								slot_flags |= slot.flags;
							}
						}

						for (uint8_t tag = 0; tag < DispatchSchedule::DEPARTURE_TAG_COUNT; tag++) {
							if (HasBit(slot_flags, tag + DispatchSlot::SDSF_FIRST_TAG)) {
								/* Pick first usable tag for new tag value */
								SB(new_value, ODFLCB_TAG_START, ODFLCB_TAG_COUNT, tag);
								break;
							}
						}
					}

					this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE, new_value);
				} else {
					this->ModifyOrder(this->OrderGetSel(), MOF_COND_COMPARATOR, index);
				}
				break;
			}

			case WID_O_COND_CARGO:
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE, index);
				break;

			case WID_O_COND_AUX_CARGO:
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_2, index);
				break;

			case WID_O_COND_SLOT:
				if (index == NEW_TRACE_RESTRICT_SLOT_ID) {
					this->query_text_widget = widget;
					ShowSlotCreationQueryString(*this);
					break;
				}
				TraceRestrictRecordRecentSlot(TraceRestrictSlotID(index));
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE, index);
				break;

			case WID_O_COND_SLOT_GROUP:
				TraceRestrictRecordRecentSlotGroup(TraceRestrictSlotGroupID(index));
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE, index);
				break;

			case WID_O_COND_COUNTER:
				if (index == NEW_TRACE_RESTRICT_COUNTER_ID) {
					this->query_text_widget = widget;
					ShowQueryString({}, STR_TRACE_RESTRICT_COUNTER_CREATE_CAPTION, MAX_LENGTH_TRACE_RESTRICT_SLOT_NAME_CHARS, this, CS_ALPHANUMERAL, {QueryStringFlag::EnableDefault, QueryStringFlag::LengthIsInChars});
					break;
				}
				TraceRestrictRecordRecentCounter(TraceRestrictCounterID(index));
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_2, index);
				break;

			case WID_O_COND_TIME_DATE:
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_2, index);
				break;

			case WID_O_COND_TIMETABLE:
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_2, index);
				break;

			case WID_O_COND_SCHED_SELECT:
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_2, index);
				break;

			case WID_O_COND_SCHED_VALUE: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o == nullptr) return;
				if (o->GetConditionVariable() == OrderConditionVariable::DispatchSlot) {
					switch (index >> 16) {
						case 0:
							this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE, (o->GetConditionValue() & GetBitMaskSC<uint16_t>(ODCB_SRC_START, ODCB_SRC_COUNT)) | index);
							break;

						case 1:
							this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE_3, index & 0xFFFF);
							break;
					}
				}
				break;
			}

			case WID_O_COND_SCHED_TEST: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o == nullptr) return;
				const uint16_t mask = GetBitMaskSC<uint16_t>(ODCB_SRC_START, ODCB_SRC_COUNT);
				uint16_t value = (o->GetConditionValue() & ~mask);
				SB(value, ODCB_SRC_START, ODCB_SRC_COUNT, index);
				this->ModifyOrder(this->OrderGetSel(), MOF_COND_VALUE, value);
				break;
			}

			case WID_O_SLOT: {
				const Order *o = this->GetOrder(this->OrderGetSel());
				if (o == nullptr) return;
				if (o->IsType(OT_SLOT_GROUP)) {
					TraceRestrictRecordRecentSlotGroup(TraceRestrictSlotGroupID(index));
					this->ModifyOrder(this->OrderGetSel(), MOF_SLOT_GROUP, index);
					break;
				}

				if (index == NEW_TRACE_RESTRICT_SLOT_ID) {
					this->query_text_widget = widget;
					ShowSlotCreationQueryString(*this);
					break;
				}
				TraceRestrictRecordRecentSlot(TraceRestrictSlotID(index));
				this->ModifyOrder(this->OrderGetSel(), MOF_SLOT, index);
				break;
			}

			case WID_O_COUNTER_OP:
				this->ModifyOrder(this->OrderGetSel(), MOF_COUNTER_OP, index);
				break;

			case WID_O_CHANGE_COUNTER:
				if (index == NEW_TRACE_RESTRICT_COUNTER_ID) {
					this->query_text_widget = widget;
					ShowQueryString({}, STR_TRACE_RESTRICT_COUNTER_CREATE_CAPTION, MAX_LENGTH_TRACE_RESTRICT_SLOT_NAME_CHARS, this, CS_ALPHANUMERAL, {QueryStringFlag::EnableDefault, QueryStringFlag::LengthIsInChars});
					break;
				}
				TraceRestrictRecordRecentCounter(TraceRestrictCounterID(index));
				this->ModifyOrder(this->OrderGetSel(), MOF_COUNTER_ID, index);
				break;

			case WID_O_DEPARTURE_VIA_TYPE:
				this->ModifyOrder(this->OrderGetSel(), MOF_DEPARTURES_SUBTYPE, index);
				break;

			case WID_O_MGMT_LIST_BTN:
				switch (index) {
					case 0: this->OrderClick_ReverseOrderList(ReverseOrderOperation::Reverse); break;
					case 1: this->OrderClick_ReverseOrderList(ReverseOrderOperation::AppendReversed); break;
					case 2: ShowSaveLoadDialog(AbstractFileType::Orderlist, SaveLoadOperation::Save, FiosOrderListInfo(this->GetVehicle())); break;
					case 3: ShowSaveLoadDialog(AbstractFileType::Orderlist, SaveLoadOperation::Load, FiosOrderListInfo(this->GetVehicle())); break;
					case 4: ShowSaveLoadDialog(AbstractFileType::Orderlist, SaveLoadOperation::Load, FiosOrderListInfo(this->GetVehicle(), this->GetVehicle()->GetNumOrders())); break;
					case 5: ShowSaveLoadDialog(AbstractFileType::Orderlist, SaveLoadOperation::Load, FiosOrderListInfo(this->GetVehicle(), this->GetVehicle()->GetNumOrders(), true)); break;
					default: NOT_REACHED();
				}
				break;

			case WID_O_MGMT_BTN:
				if (this->goto_type == OPOS_CONDITIONAL_RETARGET) {
					ResetObjectToPlace();
					break;
				}
				if (index >= 0x100 && index <= 0x100 + to_underlying(Colours::Invalid)) {
					this->ModifyOrder(this->OrderGetSel(), MOF_COLOUR, index & 0xFF);
					break;
				}
				if (index >= 0x200 && index < 0x200 + to_underlying(OrderStopLocation::End)) {
					this->ModifyOrder(this->OrderGetSel(), MOF_STOP_LOCATION, index & 0xFF);
					break;
				}
				if (index >= 0x300 && index <= 0x300 + to_underlying(DiagDirection::Invalid)) {
					this->ModifyOrder(this->OrderGetSel(), MOF_RV_TRAVEL_DIR, index & 0xFF);
					break;
				}
				switch (index) {
					case 0:
						Command<Commands::DuplicateOrder>::Post(STR_ERROR_CAN_T_INSERT_NEW_ORDER, this->vehicle->tile, this->vehicle->index, this->OrderGetSel());
						break;

					case 1:
						this->OrderClick_Goto(OPOS_CONDITIONAL_RETARGET);
						break;

					case 0x400:
						ShowSaveLoadDialog(AbstractFileType::Orderlist, SaveLoadOperation::Load, FiosOrderListInfo(this->GetVehicle(), this->OrderGetSel()));
						break;

					case 0x401:
						ShowSaveLoadDialog(AbstractFileType::Orderlist, SaveLoadOperation::Load, FiosOrderListInfo(this->GetVehicle(), this->OrderGetSel(), true));
						break;

					default:
						NOT_REACHED();
				}
				break;
		}
	}

	void OnDragDrop(Point pt, WidgetID widget) override
	{
		switch (widget) {
			case WID_O_ORDER_LIST: {
				VehicleOrderID from_order = this->OrderGetSel();
				VehicleOrderID to_order = this->GetOrderFromPt(pt.y);

				if (!(from_order == to_order || from_order == INVALID_VEH_ORDER_ID || from_order > this->GetNumOrdersOfHost() || to_order == INVALID_VEH_ORDER_ID || to_order > this->GetNumOrdersOfHost()) &&
						Command<Commands::MoveOrder>::Post(STR_ERROR_CAN_T_MOVE_THIS_ORDER, this->vehicle->tile, this->vehicle->index, from_order, to_order, 1)) {
					this->selected_order = -1;
					this->UpdateButtonState();
				}
				if (this->drag_selected && from_order == to_order && from_order < this->vehicle->GetNumOrders() &&
						EuclideanDistanceSquared(pt, this->drag_start_pt) <= 40 && (MicrosecondsRealtimeTicks() - this->drag_start_time_us) < 250000) {
					const Order *order = this->vehicle->GetOrder(from_order);
					if (order != nullptr && order->IsType(OT_LABEL) && order->GetLabelSubType() == OLST_TEXT) {
						if (this->IsWidgetActiveInLayout(WID_O_TEXT_LABEL)) this->OnClick({}, WID_O_TEXT_LABEL, 1);
					}
				}
				break;
			}

			case WID_O_DELETE:
				this->OrderClick_Delete();
				break;

			case WID_O_STOP_SHARING:
				this->OrderClick_StopSharing();
				break;
		}

		ResetObjectToPlace();

		if (this->order_over != INVALID_VEH_ORDER_ID) {
			/* End of drag-and-drop, hide dragged order destination highlight. */
			this->order_over = INVALID_VEH_ORDER_ID;
			this->SetWidgetDirty(WID_O_ORDER_LIST);
		}
	}

	EventState OnHotkey(int hotkey) override
	{
		if (this->GetOrderListCompany() != _local_company) return EventState::NotHandled;

		switch (hotkey) {
			case OHK_SKIP:           this->OrderClick_Skip(); break;
			case OHK_DELETE:         this->OrderClick_Delete(); break;
			case OHK_GOTO:           this->OrderClick_Goto(OPOS_GOTO); break;
			case OHK_NONSTOP:        this->OrderClick_Nonstop(-1); break;
			case OHK_VIA:            this->OrderClick_Nonstop(-2); break;
			case OHK_FULLLOAD:       this->OrderClick_FullLoad(OrderLoadType::FullLoadAny, true); break;
			case OHK_UNLOAD:         this->OrderClick_Unload(OrderUnloadType::Unload, true); break;
			case OHK_NEAREST_DEPOT:  this->OrderClick_NearestDepot(); break;
			case OHK_ALWAYS_SERVICE: this->OrderClick_Service(-1); break;
			case OHK_TRANSFER:       this->OrderClick_Unload(OrderUnloadType::Transfer, true); break;
			case OHK_NO_UNLOAD:      this->OrderClick_Unload(OrderUnloadType::NoUnload, true); break;
			case OHK_NO_LOAD:        this->OrderClick_FullLoad(OrderLoadType::NoLoad, true); break;
			case OHK_REFIT:          this->OrderClick_RefitHotkey(); break;
			case OHK_DUPLICATE:      this->OrderClick_DuplicateHotkey(); break;
			case OHK_RETARGET_JUMP:  this->OrderClick_RetargetJumpHotkey(); break;
			case OHK_CLOSE:          this->Close(); break;
			default: return EventState::NotHandled;
		}
		return EventState::Handled;
	}

	void OnPlaceObject([[maybe_unused]] Point pt, TileIndex tile) override
	{
		if (this->goto_type == OPOS_GOTO) {
			if (this->goto_couple_mode) {
				/* "Go to and couple": the destination is the station or depot the consist waits at. */
				if (IsTileType(tile, TileType::Station)) {
					const Station *st = Station::GetByTile(tile);
					if (st != nullptr && IsInfraUsageAllowed(this->vehicle->type, this->vehicle->owner, st->owner)) {
						Order order;
						order.MakeGoToCouple(st->index);
						if (this->InsertNewOrder(order)) {
							this->goto_couple_mode = false;
							ResetObjectToPlace();
						}
					}
				} else if (IsRailDepotTile(tile)) {
					DepotID depot_id = GetDepotIndex(tile);
					Order order;
					order.MakeGoToCouple(depot_id, ODC_ANY, CT_COUPLE_ANY_CARGO, true);
					if (this->InsertNewOrder(order)) {
						this->goto_couple_mode = false;
						ResetObjectToPlace();
					}
				}
				return;
			}

			const Order cmd = GetOrderCmdFromTile(this->vehicle, tile);
			if (cmd.IsType(OT_NOTHING)) return;

			if (this->InsertNewOrder(cmd)) {
				/* With quick goto the Go To button stays active */
				if (!_settings_client.gui.quick_goto) ResetObjectToPlace();
			}
		} else if (this->goto_type == OPOS_COND_VIA || this->goto_type == OPOS_COND_STATION) {
			if (IsTileType(tile, TileType::Station) || IsTileType(tile, TileType::Industry)) {
				const Station *st = nullptr;

				if (IsTileType(tile, TileType::Station)) {
					st = Station::GetByTile(tile);
				} else {
					const Industry *in = Industry::GetByTile(tile);
					st = in->neutral_station;
				}
				if (st != nullptr && IsInfraUsageAllowed(this->vehicle->type, this->vehicle->owner, st->owner)) {
					if (this->ModifyOrder(this->OrderGetSel(), (this->goto_type == OPOS_COND_VIA ? MOF_COND_VALUE_3 : MOF_COND_STATION_ID), st->index.base())) {
						ResetObjectToPlace();
					}
				}
			}
		} else if (this->goto_type == OPOS_DEPARTURE_VIA) {
			if (IsTileType(tile, TileType::Station) || IsTileType(tile, TileType::Industry)) {
				const BaseStation *st = nullptr;

				if (IsTileType(tile, TileType::Station)) {
					st = BaseStation::GetByTile(tile);
				} else {
					const Industry *in = Industry::GetByTile(tile);
					st = in->neutral_station;
				}
				if (st != nullptr && IsInfraUsageAllowed(this->vehicle->type, this->vehicle->owner, st->owner)) {
					Order order;
					order.MakeLabel(OLST_DEPARTURES_VIA);
					order.SetDestination(st->index);

					if (this->InsertNewOrder(order)) {
						ResetObjectToPlace();
					}
				}
			}
		}
	}

	bool OnVehicleSelect(const Vehicle *v) override
	{
		if (this->goto_couple_mode) {
			/* In "Go to and couple" pick mode, clicking a consist targets the station or depot it waits at. */
			if (IsTileType(v->tile, TileType::Station)) {
				const Station *st = Station::GetByTile(v->tile);
				if (st != nullptr && IsInfraUsageAllowed(this->vehicle->type, this->vehicle->owner, st->owner)) {
					Order order;
					order.MakeGoToCouple(st->index);
					if (this->InsertNewOrder(order)) {
						this->goto_couple_mode = false;
						ResetObjectToPlace();
					}
				}
			} else if (IsRailDepotTile(v->tile)) {
				DepotID depot_id = GetDepotIndex(v->tile);
				Order order;
				order.MakeGoToCouple(depot_id, ODC_ANY, CT_COUPLE_ANY_CARGO, true);
				if (this->InsertNewOrder(order)) {
					this->goto_couple_mode = false;
					ResetObjectToPlace();
				}
			}
			return true;
		}

		if (this->goto_type == OPOS_INSERT_FROM_VEHICLE) {
			if (Command<Commands::InsertOrdersFromVeh>::Post(STR_ERROR_CAN_T_COPY_ORDER_LIST, CommandCallback::InsertOrdersFromVehicle, this->vehicle->tile, this->vehicle->index, v->index, this->OrderGetSel())) {
				this->selected_order = -1;
				ResetObjectToPlace();
			}
			return true;
		}

		/* v is vehicle getting orders. Only copy/clone orders if vehicle doesn't have any orders yet.
		 * We disallow copying orders of other vehicles if we already have at least one order entry
		 * ourself as it easily copies orders of vehicles within a station when we mean the station.
		 * Obviously if you press CTRL on a non-empty orders vehicle you know what you are doing
		 * TODO: give a warning message */
		bool share_order = _ctrl_pressed || this->goto_type == OPOS_SHARE;
		if (this->GetNumOrdersOfHost() != 0 && !share_order) return false;

		if (Command<Commands::CloneOrder>::Post(share_order ? STR_ERROR_CAN_T_SHARE_ORDER_LIST : STR_ERROR_CAN_T_COPY_ORDER_LIST,
				this->vehicle->tile, share_order ? CO_SHARE : CO_COPY, this->vehicle->index, v->index)) {
			this->selected_order = -1;
			ResetObjectToPlace();
		}
		return true;
	}

	/**
	 * Clones an order list from a vehicle list.  If this doesn't make sense (because not all vehicles in the list have the same orders), then it displays an error.
	 * @param begin Begin iterator of the vehicle list.
	 * @param end End iterator of the vehicle list.
	 * @return This always returns true, which indicates that the contextual action handled the mouse click.
	 *         Note that it's correct behaviour to always handle the click even though an error is displayed,
	 *         because users aren't going to expect the default action to be performed just because they overlooked that cloning doesn't make sense.
	 */
	bool OnVehicleSelect(VehicleList::const_iterator begin, VehicleList::const_iterator end) override
	{
		bool share_order = _ctrl_pressed || this->goto_type == OPOS_SHARE;
		if (this->GetNumOrdersOfHost() != 0 && !share_order) return false;

		if (!share_order) {
			/* If CTRL is not pressed: If all the vehicles in this list have the same orders, then copy orders */
			if (AllEqual(begin, end, [](const Vehicle *v1, const Vehicle *v2) {
				return VehiclesHaveSameOrderList(v1, v2);
			})) {
				OnVehicleSelect(*begin);
			} else {
				ShowErrorMessage(GetEncodedString(STR_ERROR_CAN_T_COPY_ORDER_LIST), GetEncodedString(STR_ERROR_CAN_T_COPY_ORDER_VEHICLE_LIST), WarningLevel::Info);
			}
		} else {
			/* If CTRL is pressed: If all the vehicles in this list share orders, then copy orders */
			if (AllEqual(begin, end, [](const Vehicle *v1, const Vehicle *v2) {
				return v1->FirstShared() == v2->FirstShared();
			})) {
				OnVehicleSelect(*begin);
			} else {
				ShowErrorMessage(GetEncodedString(STR_ERROR_CAN_T_SHARE_ORDER_LIST), GetEncodedString(STR_ERROR_CAN_T_SHARE_ORDER_VEHICLE_LIST), WarningLevel::Info);
			}
		}

		return true;
	}

	void OnPlaceObjectAbort() override
	{
		this->goto_type = OPOS_NONE;
		this->goto_couple_mode = false;
		this->SetWidgetDirty(WID_O_GOTO);
		this->SetWidgetDirty(WID_O_COND_AUX_VIA);
		this->SetWidgetDirty(WID_O_COND_AUX_STATION);
		this->SetWidgetDirty(WID_O_MGMT_BTN);

		/* Remove drag highlighting if it exists. */
		if (this->order_over != INVALID_VEH_ORDER_ID) {
			this->order_over = INVALID_VEH_ORDER_ID;
			this->SetWidgetDirty(WID_O_ORDER_LIST);
		}
	}

	void OnMouseDrag(Point pt, WidgetID widget) override
	{
		if (this->selected_order != -1 && widget == WID_O_ORDER_LIST) {
			/* An order is dragged.. */
			VehicleOrderID from_order = this->OrderGetSel();
			VehicleOrderID to_order = this->GetOrderFromPt(pt.y);
			uint num_orders = this->GetNumOrdersOfHost();

			if (from_order != INVALID_VEH_ORDER_ID && from_order <= num_orders) {
				if (to_order != INVALID_VEH_ORDER_ID && to_order <= num_orders) { // ..over an existing order.
					this->order_over = to_order;
					this->SetWidgetDirty(widget);
				} else if (from_order != to_order && this->order_over != INVALID_VEH_ORDER_ID) { // ..outside of the order list.
					this->order_over = INVALID_VEH_ORDER_ID;
					this->SetWidgetDirty(widget);
				}
			}
		}
	}

	void OnResize() override
	{
		/* Update the scroll bar */
		this->vscroll->SetCapacityFromWidget(this, WID_O_ORDER_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	bool OnTooltip(Point pt, WidgetID widget, TooltipCloseCondition close_cond) override
	{
		switch (widget) {
			case WID_O_SHARED_ORDER_LIST: {
				if (this->GetOrderListCompany() == _local_company) {
					GuiShowTooltips(this, GetEncodedString(STR_ORDERS_VEH_WITH_SHARED_ORDERS_LIST_TOOLTIP_EXTRA, STR_ORDERS_VEH_WITH_SHARED_ORDERS_LIST_TOOLTIP), close_cond);
					return true;
				}
				return false;
			}

			case WID_O_COND_SLOT:
			case WID_O_COND_SLOT_GROUP:
			case WID_O_COND_COUNTER:
			case WID_O_SLOT:
			case WID_O_CHANGE_COUNTER:
				GuiShowTooltips(this, TraceRestrictPrepareSlotCounterSelectTooltip(this->GetWidget<NWidgetCore>(widget)->GetToolTip(), this->vehicle->type), close_cond);
				return true;

			default:
				return false;
		}
	}

	const Vehicle *GetVehicle()
	{
		return this->vehicle;
	}

	void ScrollTowardsOrder(VehicleOrderID order_pos)
	{
		this->vscroll->SetCount(this->GetNumOrdersOfHost() + 1);
		this->vscroll->ScrollTowards(order_pos);
		this->SetDirty();
	}

	static inline HotkeyList hotkeys{"order", {
		Hotkey('D', "skip", OHK_SKIP),
		Hotkey('F', "delete", OHK_DELETE),
		Hotkey('G', "goto", OHK_GOTO),
		Hotkey('H', "nonstop", OHK_NONSTOP),
		Hotkey(0, "via", OHK_VIA),
		Hotkey('J', "fullload", OHK_FULLLOAD),
		Hotkey('K', "unload", OHK_UNLOAD),
		Hotkey(0, "nearest_depot", OHK_NEAREST_DEPOT),
		Hotkey(0, "always_service", OHK_ALWAYS_SERVICE),
		Hotkey(0, "transfer", OHK_TRANSFER),
		Hotkey(0, "no_unload", OHK_NO_UNLOAD),
		Hotkey(0, "no_load", OHK_NO_LOAD),
		Hotkey(0, "refit", OHK_REFIT),
		Hotkey(0, "duplicate", OHK_DUPLICATE),
		Hotkey(0, "retarget_jump", OHK_RETARGET_JUMP),
		Hotkey(0, "close", OHK_CLOSE),
	}};
};

void InvalidateOrderListWindowOnOrderMove(VehicleID veh, VehicleOrderID from, VehicleOrderID to, uint16_t count)
{
	OrdersWindow *w = dynamic_cast<OrdersWindow *>(FindWindowById(WindowClass::VehicleOrders, veh));
	if (w != nullptr) {
		w->InvalidateData(VIWD_MODIFY_ORDERS, false);
		w->OnOrderMove(from, to, count);
	}
}

/** Nested widget definition for "your" train orders. */
static constexpr std::initializer_list<NWidgetPart> _nested_orders_train_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_O_CAPTION),
		NWidget(WWT_PUSHBTN, Colours::Grey, WID_O_TIMETABLE_VIEW), SetMinimalSize(61, 14), SetToolTip(STR_ORDERS_TIMETABLE_VIEW_TOOLTIP),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_OCCUPANCY_TOGGLE),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_OCCUPANCY_TOGGLE), SetMinimalSize(36, 12), SetStringTip(STR_ORDERS_OCCUPANCY_BUTTON, STR_ORDERS_OCCUPANCY_BUTTON_TOOLTIP),
		EndContainer(),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_O_ORDER_LIST), SetMinimalSize(372, 62), SetToolTip(STR_ORDERS_LIST_TOOLTIP), SetResize(1, 1), SetScrollbar(WID_O_SCROLLBAR), EndContainer(),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_OCCUPANCY),
			NWidget(WWT_PANEL, Colours::Grey, WID_O_OCCUPANCY_LIST), SetMinimalSize(50, 0), SetFill(0, 1), SetToolTip(STR_ORDERS_OCCUPANCY_LIST_TOOLTIP),
															SetScrollbar(WID_O_SCROLLBAR), EndContainer(),
		EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_O_SCROLLBAR),
	EndContainer(),

	/* First button row. */
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_TOP_ROW_GROUNDVEHICLE),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				/* R3R (问题 2): the non-stop control is meaningless for most order
				 * types, so it gets its own selection and is hidden entirely instead
				 * of only being greyed out. */
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_NON_STOP),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_NON_STOP), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_NON_STOP, STR_ORDER_TOOLTIP_NON_STOP), SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_TOP_LEFT),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_FULL_LOAD), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_TOGGLE_FULL_LOAD, STR_ORDER_TOOLTIP_FULL_LOAD), SetResize(1, 0),
					NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_REFIT), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_REFIT, STR_ORDER_REFIT_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_REVERSE), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_REVERSE, STR_ORDER_REVERSE_TOOLTIP), SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_TOP_MIDDLE),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_UNLOAD), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_TOGGLE_UNLOAD, STR_ORDER_TOOLTIP_UNLOAD), SetResize(1, 0),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_DEPOT_ACTION), SetMinimalSize(60, 12), SetFill(1, 0),
															SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_TOP_RIGHT),
					NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(60, 12), SetFill(1, 0), SetResize(1, 0), EndContainer(),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_REFIT_DROPDOWN), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_REFIT_AUTO, STR_ORDER_REFIT_AUTO_TOOLTIP), SetResize(1, 0),
					/* R3R (第 581 轮): "提前尝试配对" of a station-targeted coupling order;
					 * R3R (第 619 轮): plus "重连运行" toggle, sharing the 60px slot. */
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COUPLE_PREP_PAIR), SetMinimalSize(30, 12), SetFill(1, 0),
																SetStringTip(STR_ORDER_COUPLE_PREP_PAIR_BUTTON, STR_ORDER_COUPLE_PREP_PAIR_TOOLTIP), SetResize(1, 0),
						NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COUPLE_RECOUPLE_RUN), SetMinimalSize(30, 12), SetFill(1, 0),
																SetStringTip(STR_ORDER_COUPLE_RECOUPLE_RUN_BUTTON, STR_ORDER_COUPLE_RECOUPLE_RUN_TOOLTIP), SetResize(1, 0),
					EndContainer(),
				EndContainer(),
				/* R3R: extra top-row dropdown. Plane 1 = destination yard of a rail
				 * station order (GOTO_STATION). Plane 2 = couple group of a coupling
				 * order that targets a station; plane 3 = the same plus the couple
				 * side, which is only offered for coupling orders that target a depot
				 * (KI-170 / KI-172). Plane 4 = couple group offered by a waiting order
				 * (WAIT_COUPLE, KI-225).
				 *
				 * R3R (KI-262, 第 162 轮): every plane of this selection MUST stay
				 * within 60px, because the whole top row is an #NWidContainerFlag::
				 * EqualSize container: its width is (widest child * number of
				 * children), so ONE wide plane inflates all slots and with them the
				 * minimum width of the window. */
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_TOP_YARD),
					NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(60, 12), SetFill(1, 0), SetResize(1, 0), EndContainer(),
					/* R3R (KI-575): plane 1 splits its 60px between the destination
					 * yard and the "自动调节班次" marker toggle, so adding the marker
					 * does not widen the top row (see the KI-262 note above). */
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_R3R_YARD), SetMinimalSize(30, 12), SetFill(1, 0),
																SetStringTip(STR_ORDER_R3R_YARD_WHOLE, STR_ORDER_R3R_YARD_TOOLTIP), SetResize(1, 0),
						NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_R3R_SEPARATION), SetMinimalSize(30, 12), SetFill(1, 0),
																SetStringTip(STR_ORDER_R3R_SEPARATION, STR_ORDER_R3R_SEPARATION_TOOLTIP), SetResize(1, 0),
					EndContainer(),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_COUPLE_TEMP_GROUP), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_COUPLE_TEMP_GROUP_NONE, STR_ORDER_COUPLE_TEMP_GROUP_TOOLTIP), SetResize(1, 0),
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_COUPLE_SIDE), SetMinimalSize(30, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_COUPLE_SIDE_FRONT, STR_ORDER_COUPLE_SIDE_TOOLTIP), SetResize(1, 0),
						NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_COUPLE_TEMP_GROUP), SetMinimalSize(30, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_COUPLE_TEMP_GROUP_NONE, STR_ORDER_COUPLE_TEMP_GROUP_TOOLTIP), SetResize(1, 0),
					EndContainer(),
					NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_COUPLE_TEMP_GROUP), SetMinimalSize(60, 12), SetFill(1, 0),
															SetStringTip(STR_ORDER_COUPLE_TEMP_GROUP_NONE, STR_ORDER_COUPLE_TEMP_GROUP_TOOLTIP), SetResize(1, 0),
				EndContainer(),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_VARIABLE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_VARIABLE_TOOLTIP), SetResize(1, 0),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_AUX_CARGO), SetMinimalSize(124, 12), SetFill(1, 0),
													SetToolTip(STR_ORDER_CONDITIONAL_CARGO_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_TIME_DATE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_TIME_DATE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_TIMETABLE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_TIMETABLE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_COUNTER), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_COUNTER_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SCHED_SELECT), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SCHED_SELECT_TOOLTIP), SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX3),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COND_AUX_STATION), SetMinimalSize(72, 12),
													SetStringTip(STR_ORDER_CONDITIONAL_STATION, STR_ORDER_CONDITIONAL_STATION_TOOLTIP),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX2),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COND_AUX_VIA), SetMinimalSize(36, 12),
													SetStringTip(STR_ORDER_CONDITIONAL_VIA, STR_ORDER_CONDITIONAL_VIA_TOOLTIP),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SCHED_TEST), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SCHED_TEST_TOOLTIP), SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX4),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COND_AUX_REFIT_MODE), SetMinimalSize(72, 12),
													SetStringTip(STR_ORDER_CONDITIONAL_REFIT_MODE, STR_ORDER_CONDITIONAL_REFIT_MODE_TOOLTIP),
				EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_COMPARATOR), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_COMPARATOR_TOOLTIP), SetResize(1, 0),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_VALUE),
					NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_COND_VALUE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_VALUE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_COND_VALUE), SetMinimalSize(62, 12), SetFill(0, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_VALUE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_CARGO), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_CARGO_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SLOT), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SLOT_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SLOT_GROUP), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SLOT_GROUP_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SCHED_VALUE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SLOT_GROUP_TOOLTIP), SetResize(1, 0),
				EndContainer(),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_SLOT), SetMinimalSize(124, 12), SetFill(1, 0), SetResize(1, 0),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COUNTER_OP), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_TRACE_RESTRICT_COUNTER_OP_TOOLTIP), SetResize(1, 0),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_CHANGE_COUNTER), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_ORDER_CHANGE_COUNTER_TOOLTIP), SetResize(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_COUNTER_VALUE), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_TRACE_RESTRICT_COND_VALUE_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_TEXT_LABEL), SetMinimalSize(124, 12), SetFill(1, 0),
														SetStringTip(STR_ORDER_LABEL_TEXT_BUTTON, STR_ORDER_LABEL_TEXT_BUTTON_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_DEPARTURE_VIA_TYPE), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_ORDER_LABEL_DEPARTURES_VIA_TYPE_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			NWidget(WWT_PANEL, Colours::Grey), SetFill(1, 0), SetResize(1, 0), EndContainer(),
		EndContainer(),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_SHARED),
			NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_O_SHARED_ORDER_LIST), SetAspect(1), SetSpriteTip(SPR_SHARED_ORDERS_ICON, STR_ORDERS_VEH_WITH_SHARED_ORDERS_LIST_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_ADD_VEH_GROUP), SetAspect(1), SetStringTip(STR_BLACK_PLUS, STR_ORDERS_NEW_GROUP_TOOLTIP),
		EndContainer(),
	EndContainer(),

	/* Second button row. */
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_MGMT),
				NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_MGMT_BTN), SetMinimalSize(100, 12), SetFill(1, 0),
														SetStringTip(STR_ORDERS_MANAGE_ORDER, STR_ORDERS_MANAGE_ORDER_TOOLTIP), SetResize(1, 0), SetAlignment({AlignmentH::Start, AlignmentV::Top}),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_MGMT_LIST_BTN), SetMinimalSize(100, 12), SetFill(1, 0),
														SetStringTip(STR_ORDERS_MANAGE_LIST, STR_ORDERS_MANAGE_LIST_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_SKIP), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_SKIP_BUTTON, STR_ORDERS_SKIP_TOOLTIP), SetResize(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_SKIP_BACK), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_SKIP_BACK_BUTTON, STR_ORDERS_SKIP_BACK_TOOLTIP), SetResize(1, 0),
			NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_BOTTOM_MIDDLE),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_DELETE), SetMinimalSize(100, 12), SetFill(1, 0),
														SetStringTip(STR_ORDERS_DELETE_BUTTON, STR_ORDERS_DELETE_TOOLTIP), SetResize(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_STOP_SHARING), SetMinimalSize(100, 12), SetFill(1, 0),
														SetStringTip(STR_ORDERS_STOP_SHARING_BUTTON, STR_ORDERS_STOP_SHARING_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_R3R_SCHED_ACTION),
				NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(100, 12), SetFill(1, 0), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_R3R_SCHED_ACTION), SetMinimalSize(100, 12), SetFill(1, 0),
														SetStringTip(STR_ORDERS_R3R_MANUAL_ASSIGN_SCHEDULE, STR_ORDERS_R3R_MANUAL_ASSIGN_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_GOTO), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_GO_TO_BUTTON, STR_ORDERS_GO_TO_TOOLTIP_EXTRA), SetResize(1, 0),
		EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

static WindowDesc _orders_train_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "view_vehicle_orders_train", 384, 100,
	WindowClass::VehicleOrders, WindowClass::VehicleView,
	WindowDefaultFlag::Construction,
	_nested_orders_train_widgets,
	&OrdersWindow::hotkeys
);

/** Nested widget definition for "your" orders (non-train). */
static constexpr std::initializer_list<NWidgetPart> _nested_orders_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_O_CAPTION),
		NWidget(WWT_PUSHBTN, Colours::Grey, WID_O_TIMETABLE_VIEW), SetMinimalSize(61, 14), SetToolTip(STR_ORDERS_TIMETABLE_VIEW_TOOLTIP),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_OCCUPANCY_TOGGLE),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_OCCUPANCY_TOGGLE), SetMinimalSize(36, 12), SetStringTip(STR_ORDERS_OCCUPANCY_BUTTON, STR_ORDERS_OCCUPANCY_BUTTON_TOOLTIP),
		EndContainer(),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_O_ORDER_LIST), SetMinimalSize(372, 62), SetToolTip(STR_ORDERS_LIST_TOOLTIP), SetResize(1, 1), SetScrollbar(WID_O_SCROLLBAR), EndContainer(),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_OCCUPANCY),
			NWidget(WWT_PANEL, Colours::Grey, WID_O_OCCUPANCY_LIST), SetMinimalSize(50, 0), SetFill(0, 1), SetToolTip(STR_ORDERS_OCCUPANCY_LIST_TOOLTIP),
															SetScrollbar(WID_O_SCROLLBAR), EndContainer(),
		EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_O_SCROLLBAR),
	EndContainer(),

	/* First button row. */
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_TOP_ROW),
			/* Load + unload + refit buttons. */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_FULL_LOAD), SetMinimalSize(124, 12), SetFill(1, 0),
													SetStringTip(STR_ORDER_TOGGLE_FULL_LOAD, STR_ORDER_TOOLTIP_FULL_LOAD), SetResize(1, 0),
				NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_UNLOAD), SetMinimalSize(124, 12), SetFill(1, 0),
													SetStringTip(STR_ORDER_TOGGLE_UNLOAD, STR_ORDER_TOOLTIP_UNLOAD), SetResize(1, 0),
				NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_REFIT_DROPDOWN), SetMinimalSize(124, 12), SetFill(1, 0),
													SetStringTip(STR_ORDER_REFIT_AUTO, STR_ORDER_REFIT_AUTO_TOOLTIP), SetResize(1, 0),
			EndContainer(),
			/* Refit + service buttons. */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_REFIT), SetMinimalSize(186, 12), SetFill(1, 0),
													SetStringTip(STR_ORDER_REFIT, STR_ORDER_REFIT_TOOLTIP), SetResize(1, 0),
				NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_DEPOT_ACTION), SetMinimalSize(124, 12), SetFill(1, 0),
													SetResize(1, 0),
			EndContainer(),

			/* Buttons for setting a condition. */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_VARIABLE), SetMinimalSize(124, 12), SetFill(1, 0),
													SetToolTip(STR_ORDER_CONDITIONAL_VARIABLE_TOOLTIP), SetResize(1, 0),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_AUX_CARGO), SetMinimalSize(124, 12), SetFill(1, 0),
													SetToolTip(STR_ORDER_CONDITIONAL_CARGO_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_TIME_DATE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_TIME_DATE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_TIMETABLE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_TIMETABLE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_COUNTER), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_COUNTER_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SCHED_SELECT), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SCHED_SELECT_TOOLTIP), SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX3),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COND_AUX_STATION), SetMinimalSize(72, 12),
													SetStringTip(STR_ORDER_CONDITIONAL_STATION, STR_ORDER_CONDITIONAL_STATION_TOOLTIP),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX2),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COND_AUX_VIA), SetMinimalSize(36, 12),
													SetStringTip(STR_ORDER_CONDITIONAL_VIA, STR_ORDER_CONDITIONAL_VIA_TOOLTIP),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SCHED_TEST), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SCHED_TEST_TOOLTIP), SetResize(1, 0),
				EndContainer(),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_AUX4),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_COND_AUX_REFIT_MODE), SetMinimalSize(72, 12),
													SetStringTip(STR_ORDER_CONDITIONAL_REFIT_MODE, STR_ORDER_CONDITIONAL_REFIT_MODE_TOOLTIP),
				EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_COMPARATOR), SetMinimalSize(124, 12), SetFill(1, 0),
													SetToolTip(STR_ORDER_CONDITIONAL_COMPARATOR_TOOLTIP), SetResize(1, 0),
				NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_COND_VALUE),
					NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_COND_VALUE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_VALUE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_COND_VALUE), SetMinimalSize(62, 12), SetFill(0, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_VALUE_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_CARGO), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_CARGO_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SLOT), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SLOT_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SLOT_GROUP), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SLOT_GROUP_TOOLTIP), SetResize(1, 0),
					NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COND_SCHED_VALUE), SetMinimalSize(124, 12), SetFill(1, 0),
															SetToolTip(STR_ORDER_CONDITIONAL_SLOT_GROUP_TOOLTIP), SetResize(1, 0),
				EndContainer(),
			EndContainer(),

			/* Buttons for releasing a slot. */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_SLOT), SetMinimalSize(124, 12), SetFill(1, 0), SetResize(1, 0),
			EndContainer(),

			/* Buttons for changing a counter. */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_COUNTER_OP), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_TRACE_RESTRICT_COUNTER_OP_TOOLTIP), SetResize(1, 0),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_CHANGE_COUNTER), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_ORDER_CHANGE_COUNTER_TOOLTIP), SetResize(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_COUNTER_VALUE), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_TRACE_RESTRICT_COND_VALUE_TOOLTIP), SetResize(1, 0),
			EndContainer(),

			/* Buttons for changing a text label */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_TEXT_LABEL), SetMinimalSize(124, 12), SetFill(1, 0),
														SetStringTip(STR_ORDER_LABEL_TEXT_BUTTON, STR_ORDER_LABEL_TEXT_BUTTON_TOOLTIP), SetResize(1, 0),
			EndContainer(),

			/* Buttons for changing a departure board via order */
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_PANEL, Colours::Grey), SetResize(1, 0), EndContainer(),
				NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_DEPARTURE_VIA_TYPE), SetMinimalSize(124, 12), SetFill(1, 0),
														SetToolTip(STR_ORDER_LABEL_DEPARTURES_VIA_TYPE_TOOLTIP), SetResize(1, 0),
			EndContainer(),

			/* No buttons */
			NWidget(WWT_PANEL, Colours::Grey), SetFill(1, 0), SetResize(1, 0), EndContainer(),
		EndContainer(),

		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_SHARED),
			NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_O_SHARED_ORDER_LIST), SetAspect(1), SetSpriteTip(SPR_SHARED_ORDERS_ICON, STR_ORDERS_VEH_WITH_SHARED_ORDERS_LIST_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_ADD_VEH_GROUP), SetAspect(1), SetStringTip(STR_BLACK_PLUS, STR_ORDERS_NEW_GROUP_TOOLTIP),
		EndContainer(),
	EndContainer(),

	/* Second button row. */
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_MGMT),
			NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_MGMT_BTN), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_MANAGE_ORDER, STR_ORDERS_MANAGE_ORDER_TOOLTIP), SetResize(1, 0), SetAlignment({AlignmentH::Start, AlignmentV::Top}),
			NWidget(WWT_DROPDOWN, Colours::Grey, WID_O_MGMT_LIST_BTN), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_MANAGE_LIST, STR_ORDERS_MANAGE_LIST_TOOLTIP), SetResize(1, 0),
		EndContainer(),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_SKIP), SetMinimalSize(100, 12), SetFill(1, 0),
												SetStringTip(STR_ORDERS_SKIP_BUTTON, STR_ORDERS_SKIP_TOOLTIP), SetResize(1, 0),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_SKIP_BACK), SetMinimalSize(100, 12), SetFill(1, 0),
												SetStringTip(STR_ORDERS_SKIP_BACK_BUTTON, STR_ORDERS_SKIP_BACK_TOOLTIP), SetResize(1, 0),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_BOTTOM_MIDDLE),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_DELETE), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_DELETE_BUTTON, STR_ORDERS_DELETE_TOOLTIP), SetResize(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_STOP_SHARING), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_STOP_SHARING_BUTTON, STR_ORDERS_STOP_SHARING_TOOLTIP), SetResize(1, 0),
		EndContainer(),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_R3R_SCHED_ACTION),
			NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(100, 12), SetFill(1, 0), SetResize(1, 0), EndContainer(),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_O_R3R_SCHED_ACTION), SetMinimalSize(100, 12), SetFill(1, 0),
													SetStringTip(STR_ORDERS_R3R_MANUAL_ASSIGN_SCHEDULE, STR_ORDERS_R3R_MANUAL_ASSIGN_TOOLTIP), SetResize(1, 0),
		EndContainer(),
		NWidget(NWID_BUTTON_DROPDOWN, Colours::Grey, WID_O_GOTO), SetMinimalSize(100, 12), SetFill(1, 0),
											SetStringTip(STR_ORDERS_GO_TO_BUTTON, STR_ORDERS_GO_TO_TOOLTIP_EXTRA), SetResize(1, 0),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

static WindowDesc _orders_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "view_vehicle_orders", 384, 100,
	WindowClass::VehicleOrders, WindowClass::VehicleView,
	WindowDefaultFlag::Construction,
	_nested_orders_widgets,
	&OrdersWindow::hotkeys
);

/** Nested widget definition for competitor orders. */
static constexpr std::initializer_list<NWidgetPart> _nested_other_orders_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_O_CAPTION),
		NWidget(WWT_PUSHBTN, Colours::Grey, WID_O_TIMETABLE_VIEW), SetMinimalSize(61, 14), SetToolTip(STR_ORDERS_TIMETABLE_VIEW_TOOLTIP),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_OCCUPANCY_TOGGLE),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_O_OCCUPANCY_TOGGLE), SetMinimalSize(36, 12), SetStringTip(STR_ORDERS_OCCUPANCY_BUTTON, STR_ORDERS_OCCUPANCY_BUTTON_TOOLTIP),
		EndContainer(),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_O_ORDER_LIST), SetMinimalSize(372, 72), SetToolTip(STR_ORDERS_LIST_TOOLTIP), SetResize(1, 1), SetScrollbar(WID_O_SCROLLBAR), EndContainer(),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_O_SEL_OCCUPANCY),
			NWidget(WWT_PANEL, Colours::Grey, WID_O_OCCUPANCY_LIST), SetMinimalSize(50, 0), SetFill(0, 1), SetToolTip(STR_ORDERS_OCCUPANCY_LIST_TOOLTIP),
															SetScrollbar(WID_O_SCROLLBAR), EndContainer(),
		EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_O_SCROLLBAR),
			NWidget(WWT_RESIZEBOX, Colours::Grey),
		EndContainer(),
	EndContainer(),
};

static WindowDesc _other_orders_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "view_vehicle_orders_competitor", 384, 86,
	WindowClass::VehicleOrders, WindowClass::VehicleView,
	WindowDefaultFlag::Construction,
	_nested_other_orders_widgets,
	&OrdersWindow::hotkeys
);

void ShowOrdersWindow(const Vehicle *v)
{
	CloseWindowById(WindowClass::VehicleDetails, v->index, false);
	CloseWindowById(WindowClass::VehicleTimetable, v->index, false);
	if (BringWindowToFrontById(WindowClass::VehicleOrders, v->index) != nullptr) return;

	/* Using a different WindowDescs for _local_company causes problems.
	 * Due to this we have to close order windows in ChangeWindowOwner/CloseCompanyWindows,
	 * because we cannot change switch the WindowDescs and keeping the old WindowDesc results
	 * in crashed due to missing widget.
	 * TODO Rewrite the order GUI to not use different WindowDescs.
	 */
	if (R3RGetChainControlOwner(v) != _local_company) {
		new OrdersWindow(_other_orders_desc, v);
	} else {
		new OrdersWindow(v->IsGroundVehicle() ? _orders_train_desc : _orders_desc, v);
	}
}

/* R3R (第 421 轮, C-8 / E-2): order editor for an ownerless (loose) schedule. */

/* R3R (第 425 轮, REG-424-B): the ownerless schedule editor reuses the complete
 * widget tree of the regular "your train" orders window (#_nested_orders_train_widgets)
 * instead of its own hand-written one. Every control which needs a real Vehicle is
 * greyed out in R3RScheduleEditorWindow::UpdateParameterWidgets() rather than being
 * hidden, so the layout is pixel-identical to the orders window. */

/**
 * R3R (第 421 轮, C-8 / E-2): edit the orders of an ownerless (loose) schedule.
 *
 * The normal orders window cannot be used: it is keyed on a VehicleID and every one of its
 * buttons posts a vehicle command. This window therefore keeps only the parts of that window
 * which do not need a vehicle (DrawOrderString() accepts a nullptr vehicle since this round)
 * and posts the dedicated R3RLoose commands instead.
 *
 * Only the schedule itself is editable here; anything which needs a real vehicle (refitting,
 * "skip to order", occupancy of the current order) is simply not offered.
 */
struct R3RScheduleEditorWindow : Window {
private:
	OrderListID schedule;   ///< The schedule being edited.
	VehicleType vtype;      ///< Vehicle type the orders are drawn for.
	int selected = -1;      ///< Selected order, or -1 when nothing is selected.
	Scrollbar *vscroll = nullptr;

	/* R3R (第 426 轮, REG-426-A / R-1): the "前往" button has two click targets, exactly like in
	 * the orders window: the body picks a destination on the map and the arrow opens the list of
	 * fixed order types. An ownerless schedule has no vehicle, so the mode lives in these two
	 * flags instead of the orders window's goto_type/goto_couple_mode pair. */
	bool placing_goto = false;        ///< Picking a station/depot/waypoint for a plain go-to order.
	bool placing_goto_couple = false; ///< Picking the station/depot to couple at.
	bool placing_departure_via = false; ///< Picking the station of a "departures via" label.
	bool placing_conditional = false;   ///< Waiting for the row a new conditional jump targets.
	bool placing_conditional_retarget = false; ///< Waiting for the new jump target of the selected conditional.
	/** R3R (第 581 轮): the coupling order whose "提前尝试配对" button was pressed here and which
	 *  now waits for the player to pick the anchor order from the list. */
	VehicleOrderID couple_prep_armed = INVALID_VEH_ORDER_ID;

	/* R3R (第 610 轮): drag-and-drop reordering of the order list, copied from OrdersWindow. */
	VehicleOrderID order_over = INVALID_VEH_ORDER_ID; ///< Order the dragged order is hovering over.
	bool drag_selected = false;    ///< Order being dragged was the selected order.
	Point drag_start_pt{};         ///< Start point for order drags.
	uint64_t drag_start_time_us{}; ///< Start time for order drags, from MicrosecondsRealtimeTicks().

	/** Numeric entry ids used by ShowQueryString() in this window; negative so they never clash
	 *  with a widget number. */
	static constexpr int QUERY_DECOUPLE_TAIL = -10;
	static constexpr int QUERY_DECOUPLE_HEAD = -11;
	static constexpr int QUERY_LABEL_TEXT = -12; ///< R3R (第 427 轮, KI-617): text of a text label order.
	int query_text_widget = -1; ///< Which numeric query is currently open, or -1.

	OrderList *GetSchedule() const { return OrderList::GetIfValid(this->schedule); }

	VehicleOrderID GetNumOrders() const
	{
		const OrderList *ol = this->GetSchedule();
		return (ol != nullptr) ? ol->GetNumOrders() : static_cast<VehicleOrderID>(0);
	}

	/** The company which may edit this schedule; used to filter the add-order list. */
	CompanyID GetCompany() const
	{
		const OrderList *ol = this->GetSchedule();
		if (ol == nullptr) return CompanyID::Invalid();
		const CompanyID owner = ol->GetR3RScheduleOwner();
		return (owner != CompanyID::Invalid()) ? owner : _local_company;
	}

	/** The order which is currently selected, or nullptr when nothing is selected. */
	const Order *GetSelectedOrder() const
	{
		const OrderList *ol = this->GetSchedule();
		if (ol == nullptr || this->selected < 0 || this->selected >= ol->GetNumOrders()) return nullptr;
		return ol->GetOrderAt(this->selected);
	}

	/** R3R (第 610 轮): the caption text of the editor, formatted like the native orders window. */
	std::string GetScheduleCaptionLabel() const
	{
		const OrderList *const ol = this->GetSchedule();
		if (ol == nullptr) return {};
		if (!ol->GetR3RScheduleName().empty()) return ol->GetR3RScheduleName();
		const Vehicle *const first = ol->GetFirstSharedVehicle();
		if (first != nullptr) return GetString(STR_VEHICLE_NAME, first->index.base());
		return GetString(STR_R3R_SCHEDULE_UNNAMED);
	}

	/**
	 * R3R (第 610 轮): memorised selection in the native semantics -- the selected order,
	 * or the number of orders (the "End of orders" row / append position).
	 */
	VehicleOrderID OrderGetSel() const
	{
		const int num = this->selected;
		return (num >= 0 && num < this->GetNumOrders()) ? static_cast<VehicleOrderID>(num) : this->GetNumOrders();
	}

	/**
	 * R3R (第 610 轮): row under \a y (window-relative), exactly like the native orders window.
	 * @return The order index, the number of orders for the "End of orders" row, or #INVALID_VEH_ORDER_ID.
	 */
	VehicleOrderID GetOrderFromPt(int y) const
	{
		const int32_t sel = this->vscroll->GetScrolledRowFromWidget(y, this, WID_O_ORDER_LIST, WidgetDimensions::scaled.framerect.top);
		if (sel == INT32_MAX) return INVALID_VEH_ORDER_ID;
		if (sel > this->GetNumOrders()) return INVALID_VEH_ORDER_ID;
		return static_cast<VehicleOrderID>(sel);
	}

	/** Apply a modification to the selected order of this ownerless schedule. */
	void ModifySelectedOrder(ModifyOrderFlags mof, uint16_t data = 0)
	{
		if (this->GetSelectedOrder() == nullptr) return;
		Command<Commands::ModifyR3RLooseOrder>::Post(STR_ERROR_CAN_T_MODIFY_THIS_ORDER,
				this->schedule.base(), static_cast<uint16_t>(this->selected), mof, data, {}, {});
		this->SetDirty();
	}

	/** Apply a modification which carries a text, i.e. the text of a text label order.
	 *  R3R (第 427 轮, KI-617). */
	void ModifySelectedOrderText(ModifyOrderFlags mof, const std::string &text)
	{
		if (this->GetSelectedOrder() == nullptr) return;
		Command<Commands::ModifyR3RLooseOrder>::Post(STR_ERROR_CAN_T_MODIFY_THIS_ORDER,
				this->schedule.base(), static_cast<uint16_t>(this->selected), mof, 0, {}, text);
		this->SetDirty();
	}

	/**
	 * Show the parameter row which belongs to the type of the selected order and refresh its state.
	 *
	 * The editor reuses the complete widget tree of the "your train" orders window, so the
	 * parameter row is built from the very same stacked selections as there. An ownerless
	 * schedule has no vehicle, so every control which would need one is only greyed out and
	 * never hidden: the row keeps its layout, and switching the selection never resizes the
	 * window (REG-424-B).
	 */
	void UpdateParameterWidgets()
	{
		const Order *order = this->GetSelectedOrder();

		/* Fixed planes: a loose schedule has no conditional orders, no occupancy column and no
		 * shared order list, and the "skip" order needs a running vehicle. */
		/* The plane numbers are spelled out because the DisplayPane enum is private to
		 * OrdersWindow while this window only reuses its widget tree.
		 * WID_O_SEL_TOP_ROW_GROUNDVEHICLE: 0 = normal/depot row. */
		this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_ROW_GROUNDVEHICLE)->SetDisplayedPlane(0);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_OCCUPANCY)->SetDisplayedPlane(SZSP_NONE);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_NON_STOP)->SetDisplayedPlane(0);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_MGMT)->SetDisplayedPlane(0);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_BOTTOM_MIDDLE)->SetDisplayedPlane(0);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_SHARED)->SetDisplayedPlane(0);
		if (NWidgetStacked *r3r_sched_sel = this->GetWidget<NWidgetStacked>(WID_O_SEL_R3R_SCHED_ACTION); r3r_sched_sel != nullptr) {
			r3r_sched_sel->SetDisplayedPlane(0); // R3R (round 629): no vehicle -> no schedule assignment action.
		}

		this->SetWidgetDisabledState(WID_O_TIMETABLE_VIEW, true);
		this->SetWidgetDisabledState(WID_O_OCCUPANCY_TOGGLE, true);
		this->SetWidgetDisabledState(WID_O_SKIP, true);
		this->SetWidgetDisabledState(WID_O_SKIP_BACK, true);
		this->SetWidgetDisabledState(WID_O_SHARED_ORDER_LIST, true);

		/* Everything below starts out greyed out; the branch of the selected order type enables
		 * what a loose schedule can actually change without a vehicle. */
		this->SetWidgetDisabledState(WID_O_FULL_LOAD, true);
		this->SetWidgetDisabledState(WID_O_UNLOAD, true);
		this->SetWidgetDisabledState(WID_O_NON_STOP, true);
		this->SetWidgetDisabledState(WID_O_REFIT, true);
		this->SetWidgetDisabledState(WID_O_DEPOT_ACTION, true);
		this->SetWidgetDisabledState(WID_O_REFIT_DROPDOWN, true);
		this->SetWidgetDisabledState(WID_O_REVERSE, true);
		this->SetWidgetDisabledState(WID_O_COUPLE_SIDE, true);
		this->SetWidgetDisabledState(WID_O_COUPLE_TEMP_GROUP, true);
		this->SetWidgetDisabledState(WID_O_R3R_YARD, true);
		this->SetWidgetDisabledState(WID_O_R3R_SEPARATION, true);
		/* R3R (第 581 轮): the "pair early" button is only offered for a non-depot coupling
		 * order; it starts greyed out like every other vehicle-less control. */
		this->SetWidgetDisabledState(WID_O_COUPLE_PREP_PAIR, true);
		this->SetWidgetLoweredState(WID_O_COUPLE_PREP_PAIR, false);
		this->SetWidgetDisabledState(WID_O_COUPLE_RECOUPLE_RUN, true);
		this->SetWidgetLoweredState(WID_O_COUPLE_RECOUPLE_RUN, false);
		/* R3R (第 427 轮, KI-617): the label text row only applies to a text label order, the
		 * departure board row only to a departures board label. */
		this->SetWidgetDisabledState(WID_O_TEXT_LABEL, true);
		this->SetWidgetLoweredState(WID_O_TEXT_LABEL, false);
		this->SetWidgetDisabledState(WID_O_DEPARTURE_VIA_TYPE, true);

		/* Planes of the four parameter slots, in the same order as DisplayPane:
		 * WID_O_SEL_TOP_LEFT   0 = load, 1 = refit, 2 = reverse;
		 * WID_O_SEL_TOP_MIDDLE 0 = unload, 1 = service;
		 * WID_O_SEL_TOP_RIGHT  0 = empty, 1 = refit dropdown;
		 * WID_O_SEL_TOP_YARD   0 = empty, 1 = yard dropdown, 2 = couple group,
		 *                      3 = couple group + side, 4 = temporary couple group. */
		int left = 0;
		int middle = 0;
		int right = 0;
		int yard = 0;

		if (order != nullptr) {
			const bool non_stop = (order->GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS);
			switch (order->GetType()) {
				case OT_GOTO_STATION: {
					/* Without a stop at the destination station the order has no load or unload
					 * behaviour, and the command rejects changes to them. */
					const bool no_stop = (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION);
					right = 1; // refit dropdown
					yard = 1; // destination yard dropdown
					this->SetWidgetDisabledState(WID_O_FULL_LOAD, no_stop);
					this->SetWidgetDisabledState(WID_O_UNLOAD, no_stop);
					this->SetWidgetDisabledState(WID_O_NON_STOP, false);
					this->SetWidgetDisabledState(WID_O_R3R_YARD, false);
					this->SetWidgetDisabledState(WID_O_R3R_SEPARATION, false);
					this->SetWidgetLoweredState(WID_O_FULL_LOAD, IsFullLoadOrderLoadType(order->GetLoadType()));
					this->SetWidgetLoweredState(WID_O_UNLOAD, order->GetUnloadType() == OrderUnloadType::Unload);
					this->SetWidgetLoweredState(WID_O_NON_STOP, non_stop);
					/* One menu holds all three markers, so it reads as active when any is set. */
					this->SetWidgetLoweredState(WID_O_R3R_SEPARATION,
							order->HasR3RStationSeparation() || order->HasR3RWaitDispatch() || order->HasR3RStopAtStation());
					break;
				}

				case OT_GOTO_DEPOT:
					/* The refit button itself needs a vehicle; it stays visible but greyed. */
					left = 1; // refit (greyed out, needs a vehicle)
					middle = 1; // service
					this->SetWidgetDisabledState(WID_O_DEPOT_ACTION, false);
					this->SetWidgetDisabledState(WID_O_NON_STOP, false);
					this->SetWidgetLoweredState(WID_O_NON_STOP, non_stop);
					break;

				case OT_GOTO_WAYPOINT:
					left = 2; // reverse at waypoint
					this->SetWidgetDisabledState(WID_O_REVERSE, false);
					this->SetWidgetDisabledState(WID_O_NON_STOP, false);
					this->SetWidgetLoweredState(WID_O_REVERSE, order->GetWaypointFlags().Test(OrderWaypointFlag::Reverse));
					this->SetWidgetLoweredState(WID_O_NON_STOP, non_stop);
					break;

				case OT_GOTO_COUPLE:
					yard = order->GetCoupleIsDepot() ? 3 : 2; // couple group (+ side when a depot)
					this->SetWidgetDisabledState(WID_O_COUPLE_TEMP_GROUP, false);
					if (order->GetCoupleIsDepot()) {
						this->SetWidgetDisabledState(WID_O_COUPLE_SIDE, false);
						this->SetWidgetLoweredState(WID_O_COUPLE_SIDE, order->GetCoupleSide() == OCS_REAR);
					} else {
						/* R3R (第 581 轮): "提前尝试配对" lives in the right-hand slot of a
						 * station-targeted coupling order (plane 2 of WID_O_SEL_TOP_RIGHT); a
						 * depot-targeted one does not support it (D6). */
						right = 2;
						this->SetWidgetDisabledState(WID_O_COUPLE_PREP_PAIR, false);
						this->SetWidgetLoweredState(WID_O_COUPLE_PREP_PAIR,
								this->couple_prep_armed == this->selected || order->HasCouplePrepAnchor());
						this->SetWidgetDisabledState(WID_O_COUPLE_RECOUPLE_RUN, false);
						this->SetWidgetLoweredState(WID_O_COUPLE_RECOUPLE_RUN, order->HasCoupleRecoupleRun());
					}
					break;

				case OT_WAIT_COUPLE:
					yard = 4; // temporary couple group of the waiting order
					this->SetWidgetDisabledState(WID_O_COUPLE_TEMP_GROUP, false);
					break;

				case OT_DECOUPLE:
					/* The right hand dropdown doubles as the decouple boundary selector,
					 * exactly like in the orders window. */
					right = 1; // the same refit dropdown the orders window uses for the boundary
					this->SetWidgetDisabledState(WID_O_REFIT_DROPDOWN, false);
					this->SetWidgetLoweredState(WID_O_REFIT_DROPDOWN,
							order->GetDecoupleBoundaryMode() != DecoupleBoundaryMode::Auto);
					break;

				case OT_LABEL: {
					/* R3R (第 427 轮, KI-617): the text row belongs to a text label, while a
					 * departures board label uses the label subtype dropdown instead. */
					const bool is_text = (order->GetLabelSubType() == OLST_TEXT);
					this->SetWidgetDisabledState(WID_O_TEXT_LABEL, !is_text);
					this->SetWidgetLoweredState(WID_O_TEXT_LABEL, is_text);
					this->SetWidgetDisabledState(WID_O_DEPARTURE_VIA_TYPE, is_text);
					break;
				}

				default:
					break;
			}
		}

		this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_LEFT)->SetDisplayedPlane(left);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_MIDDLE)->SetDisplayedPlane(middle);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_RIGHT)->SetDisplayedPlane(right);
		this->GetWidget<NWidgetStacked>(WID_O_SEL_TOP_YARD)->SetDisplayedPlane(yard);

		/* R3R (第 426 轮, REG-426-A / R-1): the "前往" button is lowered while a destination is
		 * being picked, exactly like in the orders window. Refreshed here so that every way of
		 * leaving the mode (Abort, ESC, picking a tile) restores the button without extra calls. */
		this->SetWidgetLoweredState(WID_O_GOTO, this->placing_goto || this->placing_goto_couple);
		/* R3R (第 427 轮, KI-616): same for "修改跳转目标", which is picked from the list too. */
		this->SetWidgetLoweredState(WID_O_MGMT_BTN, this->placing_conditional_retarget);
	}

	void UpdateButtonStates()
	{
		const VehicleOrderID count = this->GetNumOrders();
		const bool has_selection = (this->selected >= 0 && this->selected < count);
		this->SetWidgetDisabledState(WID_O_DELETE, !has_selection);
		/* The management dropdown of the orders window holds "duplicate", "move up" and
		 * "move down" here; it stays usable as long as the schedule holds any order at all. */
		this->SetWidgetDisabledState(WID_O_MGMT_BTN, count == 0);
		this->SetWidgetLoweredState(WID_O_MGMT_BTN, this->placing_conditional_retarget);
	}

	/**
	 * R3R (第 610 轮): insertion position, identical to the native orders window:
	 * before the selected order, or at the end when nothing (or the End-of-orders row) is selected.
	 */
	VehicleOrderID GetInsertPosition() const
	{
		return (this->selected >= 0 && this->selected < this->GetNumOrders()) ? static_cast<VehicleOrderID>(this->selected) : INVALID_VEH_ORDER_ID;
	}

	/** Stop picking a destination on the map, if any mode is active. */
	void CancelPlacingGoto()
	{
		/* ResetObjectToPlace() also runs OnPlaceObjectAbort(), which clears both flags. */
		ResetObjectToPlace();
		this->placing_goto = false;
		this->placing_goto_couple = false;
		this->placing_departure_via = false;
		this->placing_conditional = false;
		this->placing_conditional_retarget = false;
		this->SetDirty();
	}

	/**
	 * R3R (第 426 轮, REG-426-A / R-1): start picking a destination on the map for a new order.
	 * @param couple Pick the station/depot to couple at instead of a plain destination.
	 */
	void StartPlacingGoto(bool couple)
	{
		this->CancelPlacingGoto();

		/* The flags are set after the call: starting a placement first aborts the previous one,
		 * which would clear them again. */
		SetObjectToPlaceWnd(ANIMCURSOR_PICKSTATION, PAL_NONE, HT_RECT | HT_VEHICLE, this);
		this->placing_goto = !couple;
		this->placing_goto_couple = couple;
		this->SetDirty();
	}

	/**
	 * R3R (第 427 轮, KI-615): start waiting for the row a new conditional jump targets.
	 *
	 * In the orders window "条件式跳过" is followed by a click on the target order in the list.
	 * The same applies here, only that the click never leaves this window, so no map placement
	 * mode is started.
	 * @param retarget Change the jump target of the selected conditional order instead of
	 *                 inserting a new conditional order.
	 */
	void StartPlacingConditional(bool retarget)
	{
		this->CancelPlacingGoto();
		this->placing_conditional = !retarget;
		this->placing_conditional_retarget = retarget;
		this->UpdateButtonStates();
		this->SetDirty();
	}

	/**
	 * R3R (第 427 轮, KI-615): start picking the station a "departures via" label belongs to.
	 */
	void StartPlacingDepartureVia()
	{
		this->CancelPlacingGoto();

		/* Set after the call: starting a placement aborts the previous one, which clears it. */
		SetObjectToPlaceWnd(ANIMCURSOR_PICKSTATION, PAL_NONE, HT_RECT, this);
		this->placing_departure_via = true;
		this->SetDirty();
	}

	/**
	 * Button body of "前往": start picking a destination, or leave the mode when it is already
	 * active. Mirrors the orders window, where a click on an active button resets the mode.
	 */
	void TogglePlacingGoto()
	{
		if (this->placing_goto || this->placing_goto_couple) {
			this->CancelPlacingGoto();
		} else {
			this->StartPlacingGoto(false);
		}
	}

	/**
	 * R3R (第 427 轮, KI-615): arrow of the "前往" button.
	 *
	 * The exact list the orders window offers (same order, same string ids). Nothing is left
	 * out: the two entries which need a vehicle anchor ("共享排程" and "从车辆插入命令") are
	 * listed but disabled, everything else works on the loose schedule itself. Conditional
	 * orders, departure-board labels and the slot operations are all supported.
	 */
	void ShowGotoDropDown()
	{
		DropDownList list;
		list.push_back(MakeDropDownListStringItem(STR_ORDER_GO_TO, ODDI_GO_TO, false));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_GO_TO_NEAREST_DEPOT, ODDI_GO_TO_NEAREST_DEPOT, false));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_CONDITIONAL, ODDI_CONDITIONAL, false));
		/* Only listed: a loose schedule has no vehicle to share a schedule with or to insert
		 * orders from. */
		list.push_back(MakeDropDownListStringItem(STR_ORDER_SHARE, ODDI_SHARE, true));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_INSERT_FROM_VEHICLE, ODDI_INSERT_FROM_VEHICLE, true));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_TRY_ACQUIRE_SLOT_BUTTON, ODDI_TRY_ACQUIRE_SLOT, false));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_RELEASE_SLOT_BUTTON, ODDI_RELEASE_SLOT, false));
		if (TraceRestrictSlotGroup::GetNumItems() > 0) {
			list.push_back(MakeDropDownListStringItem(STR_ORDER_RELEASE_SLOT_GROUP_BUTTON, ODDI_RELEASE_SLOT_GROUP, false));
		}
		if (_settings_client.gui.show_adv_tracerestrict_features) {
			list.push_back(MakeDropDownListStringItem(STR_ORDER_CHANGE_COUNTER_BUTTON, ODDI_CHANGE_COUNTER, false));
		}
		list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_TEXT_BUTTON, ODDI_LABEL_TEXT, false));
		list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_DEPARTURES_VIA_BUTTON, ODDI_LABEL_DEPARTURES_VIA, false));
		if (this->vtype == VehicleType::Train) {
			list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_BUTTON, ODDI_DECOUPLE, false));
			list.push_back(MakeDropDownListStringItem(STR_ORDER_GO_TO_COUPLE_BUTTON, ODDI_GOTO_COUPLE, false));
			list.push_back(MakeDropDownListStringItem(STR_ORDER_WAIT_COUPLE_BUTTON, ODDI_WAIT_COUPLE, false));
		}
		ShowDropDownList(this, std::move(list), -1, WID_O_GOTO, 0, DropDownOptions{}, DDSF_SHARED);
	}

	/** Insert an order of a fixed type (no destination to be picked) behind the selection. */
	void InsertFixedOrder(const Order &order)
	{
		DoCommandP<Commands::InsertR3RLooseOrder>(InsertLooseOrderCmdData(this->schedule.base(), this->GetInsertPosition(), order), STR_ERROR_CAN_T_DO_THIS);
		this->SetDirty();
	}

public:
	R3RScheduleEditorWindow(WindowDesc &desc, int window_number) : Window(desc)
	{
		this->schedule = OrderListID(window_number);
		/* A schedule has no vehicle type of its own; the pool only deals with train schedules,
		 * so draw with the train layout. Traffic on screen is cosmetic, not authoritative. */
		this->vtype = VehicleType::Train;

		this->CreateNestedTree();
		/* R3R (第 427 轮, KI-617): hide the occupancy column *before* the layout is built. The
		 * window used to be sized for the full orders layout with the column hidden later in
		 * OnPaint(), which left an empty strip on the right-hand side of the list. */
		this->GetWidget<NWidgetStacked>(WID_O_SEL_OCCUPANCY)->SetDisplayedPlane(SZSP_NONE);
		/* R3R (第 427 轮, KI-618): a loose schedule has no vehicle, so the occupancy measure
		 * button is not merely disabled but removed from the title bar altogether. */
		this->GetWidget<NWidgetStacked>(WID_O_SEL_OCCUPANCY_TOGGLE)->SetDisplayedPlane(SZSP_NONE);
		this->vscroll = this->GetScrollbar(WID_O_SCROLLBAR);
		this->FinishInitNested(window_number);
		this->UpdateButtonStates();
	}

	void OnInit() override
	{
		/* R3R (第 610 轮): Window::InitializeData() resets owner to INVALID_OWNER after the
		 * constructor body, so set it here: the caption bar then gets the company colour
		 * frame, exactly like the native orders window. */
		const CompanyID company = this->GetCompany();
		this->owner = Company::IsValidID(company) ? company : _local_company;
	}

	/**
	 * R3R (第 425 轮, REG-424-B): the reused orders widget tree holds no caption string (the
	 * orders window fills it from the vehicle it belongs to), so this window names itself.
	 */
	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_O_CAPTION) return GetString(STR_R3R_SCHEDULE_EDITOR_CAPTION, this->GetScheduleCaptionLabel());
		/* R3R (第 455 轮, KI-650): the reused widget tree only carries the orders window's static
		 * widget strings, so a schedule without a vehicle (no owner, no current order) showed the
		 * "none" caption in the temporary couple group dropdown whatever the selected order
		 * joins. Fill the caption from the selected order here, exactly like the orders window. */
		if (widget == WID_O_COUPLE_TEMP_GROUP) {
			const Order *order = this->GetSelectedOrder();
			if (order == nullptr || (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE))) return {};
			return GetString(STR_ORDER_COUPLE_TEMP_GROUP_SEL, CoupleTempGroupLabel(order));
		}
		return this->Window::GetWidgetString(widget, stringid);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, Dimension &fill, Dimension &resize) override
	{
		if (widget != WID_O_ORDER_LIST) return;

		/* R3R (第 610 轮): identical to OrdersWindow::UpdateWidgetSize() for the order list. */
		resize.height = GetCharacterHeight(FontSize::Normal);
		size.height = 6 * resize.height + padding.height;
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_O_ORDER_LIST, WidgetDimensions::scaled.framerect.top + WidgetDimensions::scaled.framerect.bottom);
	}

	void OnPaint() override
	{
		/* R3R (第 610 轮): keep the caption owner in sync with the schedule owner. */
		const CompanyID company = this->GetCompany();
		this->owner = Company::IsValidID(company) ? company : _local_company;
		this->vscroll->SetCount(this->GetNumOrders() + 1);
		this->UpdateButtonStates();
		this->UpdateParameterWidgets();
		this->DrawWidgets();
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_O_ORDER_LIST) return;

		/* R3R (第 610 轮): copy of OrdersWindow::DrawOrderListWidget() (minus the vehicle
		 * arrows and occupancy column): orders, drag highlight and the End-of-orders row. */
		const OrderList *const ol = this->GetSchedule();
		const int num_orders = (ol != nullptr) ? static_cast<int>(ol->GetNumOrders()) : 0;
		Rect ir = r.Shrink(WidgetDimensions::scaled.frametext, WidgetDimensions::scaled.framerect);
		const bool rtl = _current_text_dir == TD_RTL;
		uint64_t max_value = GetParamMaxValue(num_orders, 2);
		int index_column_width = GetStringBoundingBox(GetString(STR_ORDER_INDEX, max_value)).width + 2 * GetSpriteSize(rtl ? SPR_ARROW_RIGHT : SPR_ARROW_LEFT).width + WidgetDimensions::scaled.hsep_normal;
		int middle = rtl ? ir.right - index_column_width : ir.left + index_column_width;

		int y = ir.top;
		int line_height = std::max<int>(1, this->GetWidget<NWidgetBase>(WID_O_ORDER_LIST)->resize_y);

		int i = this->vscroll->GetPosition();
		auto order_at = [&](int idx) -> const Order * {
			return (ol != nullptr && idx >= 0 && idx < num_orders) ? ol->GetOrderAt(idx) : nullptr;
		};
		const Order *order = order_at(i);
		/* First draw the highlighting underground if it exists. */
		if (this->order_over != INVALID_VEH_ORDER_ID) {
			while (order != nullptr) {
				/* Don't draw anything if it extends past the end of the window. */
				if (!this->vscroll->IsVisible(i)) break;

				if (i != this->selected && i == this->order_over) {
					/* Highlight dragged order destination. */
					int top = (this->order_over < this->selected ? y : y + line_height) - WidgetDimensions::scaled.framerect.top;
					int bottom = std::min(top + 2, ir.bottom);
					top = std::max(top - 3, ir.top);
					GfxFillRect(ir.left, top, ir.right, bottom, GetColourGradient(Colours::Grey, Shade::Lightest));
					break;
				}
				y += line_height;
				i++;
				order = order_at(i);
			}

			/* Reset counters for drawing the orders. */
			y = ir.top;
			i = this->vscroll->GetPosition();
			order = order_at(i);
		}

		/* Draw the orders. */
		while (order != nullptr) {
			/* Don't draw anything if it extends past the end of the window. */
			if (!this->vscroll->IsVisible(i)) break;

			/* R3R (第 581 轮): same as the orders window -- the schedule is the list to search
			 * for the "提前配对" anchor. */
			DrawOrderString(nullptr, order, i, y, i == this->selected, false, ir.left, middle, ir.right, this->vtype,
					this->GetSchedule(), this->GetCompany());
			y += line_height;

			i++;
			order = order_at(i);
		}

		if (this->vscroll->IsVisible(i)) {
			DrawString(rtl ? ir.left : middle, rtl ? middle : ir.right, y, STR_ORDERS_END_OF_ORDERS, (i == this->selected) ? TextColour::White : TextColour::Black);
		}
	}

	void OnClick(Point pt, WidgetID widget, int click_count) override
	{
		switch (widget) {
			case WID_O_ORDER_LIST: {
				const VehicleOrderID row = this->GetOrderFromPt(pt.y);
				const int num_orders = this->GetNumOrders();
				const bool valid_row = (row != INVALID_VEH_ORDER_ID && row < num_orders);

				/* R3R (第 427 轮, KI-615): the click which follows "条件式跳过" names the order the
				 * new conditional order jumps to. It is handled before the selection moves, so the
				 * selection (which decides the insertion point) is still the one from before. */
				if (this->placing_conditional) {
					if (valid_row) {
						/* The new order is inserted before the selection, so every row at or after
						 * the insertion point shifts one down and the target index follows. */
						const VehicleOrderID insert_pos = this->GetInsertPosition();
						const VehicleOrderID target = (insert_pos != INVALID_VEH_ORDER_ID && row >= insert_pos) ? static_cast<VehicleOrderID>(row + 1) : row;
						Order order;
						order.MakeConditional(target);
						this->InsertFixedOrder(order);
					}
					this->CancelPlacingGoto();
					break;
				}

				/* R3R (第 427 轮, KI-616): "修改跳转目标" of the selected conditional order. */
				if (this->placing_conditional_retarget) {
					if (valid_row) this->ModifySelectedOrder(MOF_COND_DESTINATION, static_cast<uint16_t>(row));
					this->CancelPlacingGoto();
					break;
				}

				/* R3R (第 581 轮): while "提前尝试配对" is armed, this click names the anchor
				 * order. The attribute lives on the coupling order, so the selection is moved
				 * back to it before the command is posted. */
				if (this->couple_prep_armed != INVALID_VEH_ORDER_ID) {
					const VehicleOrderID armed = this->couple_prep_armed;
					this->couple_prep_armed = INVALID_VEH_ORDER_ID;
					if (valid_row) {
						/* R3R (第 628 轮, KI-860): 路点不能当提前配对锚点。 */
						const Order *const anchor_order = (this->GetSchedule() != nullptr)
								? this->GetSchedule()->GetOrderAt(row) : nullptr;
						if (anchor_order != nullptr &&
								(anchor_order->IsType(OT_GOTO_STATION) || anchor_order->IsType(OT_GOTO_DEPOT))) {
							this->selected = armed;
							this->ModifySelectedOrder(MOF_COUPLE_PREP_PAIR, static_cast<uint16_t>(row + 1));
						}
					}
					this->UpdateParameterWidgets();
					this->UpdateButtonStates();
					this->SetDirty();
					break;
				}

				/* R3R (第 610 轮): Ctrl+click scrolls to the order's destination, like the native
				 * orders window (an ownerless schedule has no vehicle: GetLocation(nullptr)). */
				if (_ctrl_pressed && valid_row) {
					const Order *const order = this->GetSchedule()->GetOrderAt(row);
					if (order != nullptr) {
						TileIndex xy = order->GetLocation(nullptr);
						if (xy == INVALID_TILE) xy = order->GetAuxiliaryLocation(_shift_pressed);
						if (xy != INVALID_TILE) {
							ScrollMainWindowToTile(xy);
							return;
						}
					}
				}

				/* This order won't be selected any more, close all child windows and dropdowns */
				this->CloseChildWindows();
				HideDropDownMenu(this);

				const bool can_edit = (this->GetCompany() == _local_company);
				const bool was_selected = (row == this->selected);

				if (row == INVALID_VEH_ORDER_ID || !can_edit) {
					/* Deselect clicked order */
					this->selected = -1;
					this->UpdateButtonStates();
					this->SetDirty();
					return;
				} else if (row == this->selected) {
					if (row >= num_orders) {
						this->UpdateButtonStates();
						this->SetDirty();
						return;
					}

					const Order *order = (this->GetSchedule() != nullptr) ? this->GetSchedule()->GetOrderAt(row) : nullptr;
					if (order == nullptr) {
						this->UpdateButtonStates();
						this->SetDirty();
						return;
					}

					if (order->IsType(OT_LABEL) && order->GetLabelSubType() == OLST_TEXT && click_count > 1) {
						if (this->IsWidgetActiveInLayout(WID_O_TEXT_LABEL)) this->OnClick({}, WID_O_TEXT_LABEL, click_count);
						return;
					}
					if (order->IsType(OT_GOTO_STATION) && click_count > 1) {
						OrderStopLocation osl = static_cast<OrderStopLocation>((to_underlying(order->GetStopLocation()) + 1) % to_underlying(OrderStopLocation::End));
						if (osl == OrderStopLocation::Through && !_settings_client.gui.show_adv_load_mode_features) {
							osl = OrderStopLocation::NearEnd;
						}
						this->ModifySelectedOrder(MOF_STOP_LOCATION, to_underlying(osl));
						return;
					}
				} else {
					/* Select clicked order (the End-of-orders row is selectable, like native). */
					this->selected = row;
					this->UpdateButtonStates();
					this->SetDirty();
				}

				if (can_edit) {
					/* Activate drag and drop */
					this->drag_selected = was_selected;
					this->drag_start_pt = pt;
					this->drag_start_time_us = MicrosecondsRealtimeTicks();
					SetObjectToPlaceWnd(SPR_CURSOR_MOUSE, PAL_NONE, HT_DRAG, this);
				}
				break;
			}

			/* Parameter row: every one of these widgets opens a drop down directly (main area and
			 * arrow alike), because a toggle-only main area would be ambiguous for a schedule
			 * whose current order has no "natural" value to flip. */
			case WID_O_FULL_LOAD: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_STATION)) break;
				/* Bits 1 and 5 are the empty separators, bit 6 is the cargo type picker which
				 * needs a vehicle and is therefore not offered here. */
				ShowDropDownMenu(this, _order_full_load_dropdown, to_underlying(order->GetLoadType()),
						WID_O_FULL_LOAD, 0, 0x62 /* 110 0010 */, 0, DDSF_SHARED);
				break;
			}

			case WID_O_UNLOAD: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_STATION)) break;
				/* Bit 3 is the empty separator, bit 5 is the cargo type picker which needs a
				 * vehicle and is therefore not offered here. */
				ShowDropDownMenu(this, _order_unload_dropdown, to_underlying(order->GetUnloadType()),
						WID_O_UNLOAD, 0, 0x28 /* 10 1000 */, 0, DDSF_SHARED);
				break;
			}

			case WID_O_NON_STOP: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr) break;
				ShowDropDownMenu(this, _order_non_stop_dropdown, to_underlying(order->GetNonStopType()), widget,
						_settings_game.order.nonstop_only ? 5 : 0,
						order->IsType(OT_GOTO_STATION) ? 0 : (order->IsType(OT_GOTO_WAYPOINT) ? 3 : 12), 0, DDSF_SHARED);
				break;
			}

			case WID_O_REVERSE: {
				/* R3R (第 611 轮): 无主排程编辑器的路点「换向」按钮此前只有
				 * UpdateParameterWidgets 把它设成可点击，OnClick 里却没有这一支，
				 * 于是看起来能按、按了没反应。照抄原生 OrdersWindow::OnClick 的
				 * 做法翻转 OrderWaypointFlag::Reverse 并走 ModifyR3RLooseOrder。 */
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_WAYPOINT)) break;
				this->ModifySelectedOrder(MOF_WAYPOINT_FLAGS,
						order->GetWaypointFlags().Flip(OrderWaypointFlag::Reverse).base());
				break;
			}

			case WID_O_DEPOT_ACTION: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_DEPOT)) break;
				ShowDropDownMenu(this, _order_depot_action_dropdown, DepotActionStringIndex(order),
						WID_O_DEPOT_ACTION, 0, _settings_client.gui.show_depot_sell_gui ? 0 : (1 << DA_SELL), 0, DDSF_SHARED);
				break;
			}

			case WID_O_R3R_YARD: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_STATION)) break;
				int selected;
				DropDownList list = R3RYardDropDownList(order, selected);
				ShowDropDownList(this, std::move(list), selected, WID_O_R3R_YARD, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_COUPLE_SIDE: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_COUPLE)) break;
				int selected;
				DropDownList list = CoupleSideDropDownList(order, selected);
				ShowDropDownList(this, std::move(list), selected, WID_O_COUPLE_SIDE, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_COUPLE_PREP_PAIR: {
				/* R3R (第 581 轮): press = arm and pick the anchor order from the list; press again
				 * to disarm; pressing on an order which already has the attribute clears it. */
				const Order *const prep_order = this->GetSelectedOrder();
				if (prep_order == nullptr || !prep_order->IsType(OT_GOTO_COUPLE) || prep_order->GetCoupleIsDepot()) break;
				if (this->couple_prep_armed == this->selected) {
					this->couple_prep_armed = INVALID_VEH_ORDER_ID;
				} else if (prep_order->HasCouplePrepAnchor()) {
					this->couple_prep_armed = INVALID_VEH_ORDER_ID;
					this->ModifySelectedOrder(MOF_COUPLE_PREP_PAIR, 0);
				} else {
					this->couple_prep_armed = static_cast<VehicleOrderID>(this->selected);
				}
				this->UpdateParameterWidgets();
				this->SetDirty();
				break;
			}

			case WID_O_COUPLE_RECOUPLE_RUN: {
				/* R3R (第 619 轮): toggle 「与被挂列车重连运行」 on the selected coupling order. */
				const Order *const couple_order = this->GetSelectedOrder();
				if (couple_order == nullptr || !couple_order->IsType(OT_GOTO_COUPLE)) break;
				this->ModifySelectedOrder(MOF_COUPLE_RECOUPLE_RUN, couple_order->HasCoupleRecoupleRun() ? 0 : 1);
				this->UpdateParameterWidgets();
				this->SetDirty();
				break;
			}

			case WID_O_COUPLE_TEMP_GROUP: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE))) break;
				int selected;
				DropDownList list = CoupleTempGroupDropDownList(order, this->GetCompany(), selected);
				ShowDropDownList(this, std::move(list), selected, widget, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_TEXT_LABEL: {
				/* R3R (第 427 轮, KI-617): the text of a text label order, entered in a query box
				 * like in the orders window. No vehicle is needed for it. */
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_LABEL)) break;
				this->query_text_widget = QUERY_LABEL_TEXT;
				ShowQueryString(order->GetLabelText(), STR_ORDER_LABEL_TEXT_CAPTION, NUM_CARGO - 1, this, CS_ALPHANUMERAL, {});
				break;
			}

			case WID_O_DEPARTURE_VIA_TYPE: {
				/* R3R (第 427 轮, KI-617): a departures board label can be shown or hidden again. */
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_LABEL)) break;
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_DEPARTURES_SHOW_AS_VIA, OLST_DEPARTURES_VIA, false));
				list.push_back(MakeDropDownListStringItem(STR_ORDER_LABEL_DEPARTURES_REMOVE_VIA, OLST_DEPARTURES_REMOVE_VIA, false));
				ShowDropDownList(this, std::move(list), order->GetLabelSubType(), WID_O_DEPARTURE_VIA_TYPE, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			case WID_O_R3R_SEPARATION: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_STATION)) break;
				DropDownList list;
				list.push_back(MakeDropDownListCheckedItem(order->HasR3RStationSeparation(), STR_ORDER_R3R_SEPARATION, 0, false));
				list.push_back(MakeDropDownListCheckedItem(order->HasR3RWaitDispatch(), STR_ORDER_R3R_WAIT_DISPATCH, 1, false));
				list.push_back(MakeDropDownListCheckedItem(order->HasR3RStopAtStation(), STR_ORDER_R3R_STOP_AT_STATION, 2, false));
				ShowDropDownList(this, std::move(list), -1, WID_O_R3R_SEPARATION, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_REFIT_DROPDOWN: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_DECOUPLE)) break;
				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_DETAILS_AUTO, 0, false));
				list.push_back(MakeDropDownListDividerItem());
				list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_QUERY_TAIL, 1, false));
				list.push_back(MakeDropDownListStringItem(STR_ORDER_DECOUPLE_QUERY_HEAD, 2, false));
				int selected = 0;
				switch (order->GetDecoupleBoundaryMode()) {
					case DecoupleBoundaryMode::TailSegments:
						selected = 1;
						break;

					case DecoupleBoundaryMode::HeadBoundary:
						selected = 2;
						break;

					case DecoupleBoundaryMode::Auto:
					case DecoupleBoundaryMode::End:
						break;
				}
				ShowDropDownList(this, std::move(list), selected, WID_O_REFIT_DROPDOWN, 0, {}, DDSF_SHARED);
				break;
			}

			case WID_O_GOTO:
				/* R3R (第 426 轮, REG-426-A / R-1): the button body picks a destination on the map
				 * and the arrow opens the fixed list, exactly the split of the orders window. */
				if (this->GetWidget<NWidgetLeaf>(widget)->ButtonHit(pt)) {
					this->TogglePlacingGoto();
				} else {
					this->ShowGotoDropDown();
				}
				break;

			case WID_O_DELETE:
				if (this->selected >= 0 && this->selected < this->GetNumOrders()) {
					const int selected = this->selected + (int)_networking;
					if (Command<Commands::DeleteR3RLooseOrder>::Post(STR_ERROR_CAN_T_DO_THIS, this->schedule.base(), static_cast<uint16_t>(this->selected))) {
						this->selected = (selected >= this->GetNumOrders()) ? -1 : selected;
						this->UpdateButtonStates();
						this->SetDirty();
					}
				}
				break;

			case WID_O_MGMT_BTN: {
				/* R3R (第 427 轮, KI-616): the same management dropdown the orders window shows.
				 * Everything it offers is listed here too; only the entries which genuinely need
				 * a vehicle anchor (the road-vehicle travel direction and the import of another
				 * vehicle's order list) are left out, because a loose schedule is always a train
				 * schedule and has no vehicle to import from. */
				const VehicleOrderID count = this->GetNumOrders();
				if (count == 0) break;

				const bool has_selection = (this->selected >= 0 && this->selected < count);
				const Order *order = has_selection ? this->GetSelectedOrder() : nullptr;

				DropDownList list;
				list.push_back(MakeDropDownListStringItem(STR_ORDER_DUPLICATE_ORDER, 0, !has_selection));
				list.push_back(MakeDropDownListStringItem(STR_R3R_SCHEDULE_EDITOR_MOVE_UP, 1, !has_selection || this->selected == 0));
				list.push_back(MakeDropDownListStringItem(STR_R3R_SCHEDULE_EDITOR_MOVE_DOWN, 2, !has_selection || this->selected + 1 >= count));
				if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
					list.push_back(MakeDropDownListStringItem(STR_ORDER_CHANGE_JUMP_TARGET, 3, false));
				}

				if (order != nullptr && this->vtype == VehicleType::Train && order->IsType(OT_GOTO_STATION) &&
						(order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) == 0) {
					const OrderStopLocation osl = order->GetStopLocation();
					list.push_back(MakeDropDownListDividerItem());
					list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::NearEnd, STR_ORDER_STOP_LOCATION_NEAR_END, 0x200 + to_underlying(OrderStopLocation::NearEnd), false));
					list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::Middle, STR_ORDER_STOP_LOCATION_MIDDLE, 0x200 + to_underlying(OrderStopLocation::Middle), false));
					list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::FarEnd, STR_ORDER_STOP_LOCATION_FAR_END, 0x200 + to_underlying(OrderStopLocation::FarEnd), false));
					if (osl == OrderStopLocation::Through || _settings_client.gui.show_adv_load_mode_features) {
						/* Passengers may not be through-loaded. A loose schedule has no vehicles, so
						 * the check the orders window does on the consist is skipped here and the
						 * command layer remains the only guard. */
						list.push_back(MakeDropDownListCheckedItem(osl == OrderStopLocation::Through, STR_ORDER_STOP_LOCATION_THROUGH, 0x200 + to_underlying(OrderStopLocation::Through), !_settings_client.gui.show_adv_load_mode_features));
					}
				}

				if (order != nullptr && !order->IsType(OT_IMPLICIT)) {
					list.push_back(MakeDropDownListDividerItem());
					const Colours current_colour = order->GetColour();
					list.push_back(MakeDropDownListCheckedItem(current_colour == Colours::Invalid, STR_COLOUR_DEFAULT, 0x100 + to_underlying(Colours::Invalid), false));
					auto add_colour = [&](Colours colour) {
						list.push_back(MakeDropDownListCheckedItem(current_colour == colour, STR_COLOUR_DARK_BLUE + to_underlying(colour), 0x100 + to_underlying(colour), false));
					};
					add_colour(Colours::Yellow);
					add_colour(Colours::LightBlue);
					add_colour(Colours::Green);
					add_colour(Colours::Orange);
					add_colour(Colours::Pink);
				}

				ShowDropDownList(this, std::move(list), -1, WID_O_MGMT_BTN, 0, DropDownOptions{}, DDSF_SHARED);
				break;
			}

			default:
				break;
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int click_result) override
	{
		switch (widget) {
			case WID_O_GOTO:
				/* R3R (第 426 轮, REG-426-A / R-1): the values of the orders window dropdown.
				 * Destination orders start the pick-on-map mode, the fixed types are inserted
				 * straight away. */
				switch (index) {
					case ODDI_GO_TO:
						this->StartPlacingGoto(false);
						break;

					case ODDI_GOTO_COUPLE:
						this->StartPlacingGoto(true);
						break;

					case ODDI_WAIT_COUPLE: {
						Order order;
						order.MakeWaitCouple();
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_DECOUPLE: {
						Order order;
						order.MakeDecouple(ODF_DECOUPLE, 0);
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_GO_TO_NEAREST_DEPOT: {
						/* R3R (第 427 轮, KI-615): without a vehicle the depot is resolved when
						 * the schedule runs, which is exactly what the nearest-depot order is. */
						Order order;
						order.MakeGoToDepot(DepotID::Invalid(), {OrderDepotTypeFlag::PartOfOrders},
								(_settings_client.gui.new_nonstop || _settings_game.order.nonstop_only) && this->vtype != VehicleType::Aircraft ? ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS : ONSF_STOP_EVERYWHERE);
						order.SetDepotActionType(ODATFB_NEAREST_DEPOT);
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_CONDITIONAL:
						this->StartPlacingConditional(false);
						break;

					case ODDI_TRY_ACQUIRE_SLOT: {
						Order order;
						order.MakeTryAcquireSlot();
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_RELEASE_SLOT: {
						Order order;
						order.MakeReleaseSlot();
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_RELEASE_SLOT_GROUP: {
						Order order;
						order.MakeReleaseSlotGroup();
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_CHANGE_COUNTER: {
						Order order;
						order.MakeChangeCounter();
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_LABEL_TEXT: {
						Order order;
						order.MakeLabel(OLST_TEXT);
						this->InsertFixedOrder(order);
						break;
					}

					case ODDI_LABEL_DEPARTURES_VIA:
						this->StartPlacingDepartureVia();
						break;

					default:
						break;
				}
				break;

			case WID_O_MGMT_BTN:
				/* R3R (第 425 轮, REG-424-B): duplicate / move up / move down of the selected
				 * order, posted through the loose-schedule commands.
				 * R3R (第 427 轮, KI-616): plus the entries the orders window has in the same
				 * dropdown — change jump target, stop location and colour. */
				if (this->placing_conditional_retarget) {
					/* A second click on the management button cancels the mode, as in the orders
					 * window where it aborts the placement. */
					this->CancelPlacingGoto();
					break;
				}
				if (index >= 0x100 && index <= 0x100 + to_underlying(Colours::Invalid)) {
					/* 0x100 + Colours::Invalid (0x1FF) is the "default colour" entry, so the range
					 * has to reach exactly that value and not stop short of 0x200. */
					this->ModifySelectedOrder(MOF_COLOUR, static_cast<uint16_t>(index & 0xFF));
					break;
				}
				if (index >= 0x200 && index < 0x300) {
					this->ModifySelectedOrder(MOF_STOP_LOCATION, static_cast<uint16_t>(index & 0xFF));
					break;
				}
				switch (index) {
					case 3:
						this->StartPlacingConditional(true);
						break;

					case 0:
						if (this->selected >= 0) {
							Command<Commands::DuplicateR3RLooseOrder>::Post(STR_ERROR_CAN_T_DO_THIS, this->schedule.base(), static_cast<uint16_t>(this->selected));
						}
						break;

					case 1:
						if (this->selected > 0) {
							Command<Commands::MoveR3RLooseOrder>::Post(STR_ERROR_CAN_T_DO_THIS, this->schedule.base(), static_cast<uint16_t>(this->selected), static_cast<uint16_t>(this->selected - 1), static_cast<uint16_t>(1));
							this->selected--;
							this->SetDirty();
						}
						break;

					case 2:
						if (this->selected >= 0 && this->selected + 1 < this->GetNumOrders()) {
							Command<Commands::MoveR3RLooseOrder>::Post(STR_ERROR_CAN_T_DO_THIS, this->schedule.base(), static_cast<uint16_t>(this->selected), static_cast<uint16_t>(this->selected + 1), static_cast<uint16_t>(1));
							this->selected++;
							this->SetDirty();
						}
						break;

					default:
						break;
				}
				break;

			case WID_O_FULL_LOAD:
				/* Cargo type load (index 6) needs a vehicle specific cargo picker and is hidden. */
				if (index >= 0 && index <= 4) this->ModifySelectedOrder(MOF_LOAD, static_cast<uint16_t>(index));
				break;

			case WID_O_UNLOAD: {
				/* Cargo type unload (index 5) needs a vehicle specific cargo picker and is hidden. */
				if (index < 0 || index > 4) break;
				const OrderUnloadType unload_type = static_cast<OrderUnloadType>(index);
				const Order *order = this->GetSelectedOrder();
				/* The command reports an error when the value does not change, so do not ask. */
				if (order != nullptr && order->GetUnloadType() != unload_type) {
					this->ModifySelectedOrder(MOF_UNLOAD, static_cast<uint16_t>(index));
				}
				if (unload_type == OrderUnloadType::Transfer || unload_type == OrderUnloadType::Unload) {
					/* Transfer and unload orders with leave empty as default, like the vehicle window. */
					this->ModifySelectedOrder(MOF_LOAD, to_underlying(OrderLoadType::NoLoad));
				}
				break;
			}

			case WID_O_NON_STOP:
				if (index >= 0) this->ModifySelectedOrder(MOF_NON_STOP, static_cast<uint16_t>(index));
				break;

			case WID_O_DEPOT_ACTION:
				if (index >= 0) this->ModifySelectedOrder(MOF_DEPOT_ACTION, static_cast<uint16_t>(index));
				break;

			case WID_O_R3R_YARD:
				if (index >= 0 && index <= Station::R3R_MAX_YARDS) this->ModifySelectedOrder(MOF_R3R_YARD, static_cast<uint16_t>(index));
				break;

			case WID_O_DEPARTURE_VIA_TYPE:
				/* R3R (第 427 轮, KI-617): show or hide a station on the departures board. */
				if (index >= 0) this->ModifySelectedOrder(MOF_DEPARTURES_SUBTYPE, static_cast<uint16_t>(index));
				break;

			case WID_O_COUPLE_SIDE:
				if (index >= 0 && index < OCS_END) this->ModifySelectedOrder(MOF_COUPLE_SIDE, static_cast<uint16_t>(index));
				break;

			case WID_O_COUPLE_TEMP_GROUP:
				if (index >= 0) this->ModifySelectedOrder(MOF_COUPLE_TEMP_GROUP, static_cast<uint16_t>(index));
				break;

			case WID_O_R3R_SEPARATION: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_GOTO_STATION)) break;

				/* The three markers (separation / wait-dispatch / stop-on-arrival) are mutually
				 * exclusive: set the requested one first, then clear the others. The follow-up
				 * changes only happen when the first one really took effect, so a refused command
				 * cannot drop any marker. */
				if (index == 0) {
					if (order->HasR3RStationSeparation()) {
						this->ModifySelectedOrder(MOF_R3R_STATION_SEPARATION, 0);
					} else {
						this->ModifySelectedOrder(MOF_R3R_STATION_SEPARATION, 1);
						const Order *after = this->GetSelectedOrder();
						if (after != nullptr && after->HasR3RStationSeparation() && after->HasR3RWaitDispatch()) {
							this->ModifySelectedOrder(MOF_R3R_WAIT_DISPATCH, 0);
						}
						after = this->GetSelectedOrder();
						if (after != nullptr && after->HasR3RStationSeparation() && after->HasR3RStopAtStation()) {
							this->ModifySelectedOrder(MOF_R3R_STOP_AT_STATION, 0);
						}
					}
				} else if (index == 1) {
					if (order->HasR3RWaitDispatch()) {
						this->ModifySelectedOrder(MOF_R3R_WAIT_DISPATCH, 0);
					} else {
						this->ModifySelectedOrder(MOF_R3R_WAIT_DISPATCH, 1);
						const Order *after = this->GetSelectedOrder();
						if (after != nullptr && after->HasR3RWaitDispatch() && after->HasR3RStationSeparation()) {
							this->ModifySelectedOrder(MOF_R3R_STATION_SEPARATION, 0);
						}
						after = this->GetSelectedOrder();
						if (after != nullptr && after->HasR3RWaitDispatch() && after->HasR3RStopAtStation()) {
							this->ModifySelectedOrder(MOF_R3R_STOP_AT_STATION, 0);
						}
					}
				} else if (index == 2) {
					if (order->HasR3RStopAtStation()) {
						this->ModifySelectedOrder(MOF_R3R_STOP_AT_STATION, 0);
					} else {
						this->ModifySelectedOrder(MOF_R3R_STOP_AT_STATION, 1);
						const Order *after = this->GetSelectedOrder();
						if (after != nullptr && after->HasR3RStopAtStation() && after->HasR3RStationSeparation()) {
							this->ModifySelectedOrder(MOF_R3R_STATION_SEPARATION, 0);
						}
						after = this->GetSelectedOrder();
						if (after != nullptr && after->HasR3RStopAtStation() && after->HasR3RWaitDispatch()) {
							this->ModifySelectedOrder(MOF_R3R_WAIT_DISPATCH, 0);
						}
					}
				}
				break;
			}

			case WID_O_REFIT_DROPDOWN: {
				const Order *order = this->GetSelectedOrder();
				if (order == nullptr || !order->IsType(OT_DECOUPLE)) break;

				if (index <= 0) {
					/* Reset to automatic boundary detection. */
					if (order->GetDecoupleBoundaryMode() != DecoupleBoundaryMode::Auto) {
						this->ModifySelectedOrder(MOF_DECOUPLE_BOUNDARY, to_underlying(DecoupleBoundaryMode::Auto) << 8);
					}
					break;
				}

				const bool head = (index >= 2);
				const DecoupleBoundaryMode mode = head ? DecoupleBoundaryMode::HeadBoundary : DecoupleBoundaryMode::TailSegments;
				uint value = 1;
				if (order->GetDecoupleBoundaryMode() == mode) value = order->GetDecoupleBoundaryValue();

				this->query_text_widget = head ? QUERY_DECOUPLE_HEAD : QUERY_DECOUPLE_TAIL;
				ShowQueryString(GetString(STR_JUST_INT, value),
						head ? STR_ORDER_DECOUPLE_HEAD_VALUE_CAPTION : STR_ORDER_DECOUPLE_TAIL_VALUE_CAPTION,
						2, this, CS_NUMERAL, {});
				break;
			}

			default:
				break;
		}
	}

	/**
	 * Handle the numeric entry of the decouple boundary widgets.
	 * @param str The entered number, if any.
	 */
	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (this->query_text_widget != QUERY_DECOUPLE_TAIL &&
				this->query_text_widget != QUERY_DECOUPLE_HEAD &&
				this->query_text_widget != QUERY_LABEL_TEXT) return;
		const int widget = this->query_text_widget;
		this->query_text_widget = -1;

		if (widget == QUERY_LABEL_TEXT) {
			/* R3R (第 427 轮, KI-617): the text of a text label order. An empty text is a valid
			 * value, so only a cancelled query keeps the old text. */
			if (!str.has_value()) return;
			const Order *order = this->GetSelectedOrder();
			if (order == nullptr || !order->IsType(OT_LABEL)) return;
			this->ModifySelectedOrderText(MOF_LABEL_TEXT, *str);
			return;
		}

		if (!str.has_value() || str->empty()) return;
		const auto value = ParseInteger<uint>(*str);
		if (!value.has_value()) return;

		const Order *order = this->GetSelectedOrder();
		if (order == nullptr || !order->IsType(OT_DECOUPLE)) return;

		const DecoupleBoundaryMode mode = (widget == QUERY_DECOUPLE_HEAD) ? DecoupleBoundaryMode::HeadBoundary : DecoupleBoundaryMode::TailSegments;
		const uint8_t clamped = static_cast<uint8_t>(Clamp<uint>(*value, 1, 63));
		if (order->GetDecoupleBoundaryMode() == mode && order->GetDecoupleBoundaryValue() == clamped) return;
		this->ModifySelectedOrder(MOF_DECOUPLE_BOUNDARY, static_cast<uint16_t>((to_underlying(mode) << 8) | clamped));
	}

	/**
	 * R3R (第 426 轮, REG-426-A / R-1): turn the tile clicked on the map into an order, exactly
	 * like OrdersWindow::OnPlaceObject() does. Without a vehicle only the tile itself can be
	 * consulted, which is why GetLooseOrderCmdFromTile() exists.
	 */
	void OnPlaceObject([[maybe_unused]] Point pt, TileIndex tile) override
	{
		Order order;

		if (this->placing_goto_couple) {
			/* "前往挂接": the destination is the station or depot the consist waits at. */
			if (IsTileType(tile, TileType::Station)) {
				const Station *st = Station::GetByTile(tile);
				if (st == nullptr || !IsInfraUsageAllowed(this->vtype, this->GetCompany(), st->owner)) return;
				order.MakeGoToCouple(st->index);
			} else if (IsRailDepotTile(tile)) {
				order.MakeGoToCouple(GetDepotIndex(tile), ODC_ANY, CT_COUPLE_ANY_CARGO, true);
			} else {
				return;
			}
		} else if (this->placing_departure_via) {
			/* R3R (第 427 轮, KI-615): "出发看板经由" - a label order carrying the station whose
			 * departures board the label belongs to. */
			if (!IsTileType(tile, TileType::Station)) return;
			const Station *st = Station::GetByTile(tile);
			if (st == nullptr || !IsInfraUsageAllowed(this->vtype, this->GetCompany(), st->owner)) return;
			order.MakeLabel(OLST_DEPARTURES_VIA);
			order.SetDestination(st->index);
		} else if (this->placing_goto) {
			order = GetLooseOrderCmdFromTile(this->vtype, this->GetCompany(), tile);
			if (order.IsType(OT_NOTHING)) return;
		} else {
			return;
		}

		DoCommandP<Commands::InsertR3RLooseOrder>(InsertLooseOrderCmdData(this->schedule.base(), this->GetInsertPosition(), order), STR_ERROR_CAN_T_DO_THIS);
		this->SetDirty();

		/* Like the orders window: with quick goto the plain destination mode stays active, the
		 * couple mode always ends after one destination. */
		if (this->placing_goto_couple || !_settings_client.gui.quick_goto) ResetObjectToPlace();
	}

	/* R3R (第 610 轮): order list drag-and-drop / double-click interactions, copied from
	 * OrdersWindow so the ownerless schedule editor behaves exactly like the native window. */
	void OnMouseDrag(Point pt, WidgetID widget) override
	{
		if (this->selected != -1 && widget == WID_O_ORDER_LIST) {
			/* An order is dragged.. */
			const VehicleOrderID from_order = this->OrderGetSel();
			const VehicleOrderID to_order = this->GetOrderFromPt(pt.y);
			const uint num_orders = this->GetNumOrders();

			if (from_order != INVALID_VEH_ORDER_ID && from_order <= num_orders) {
				if (to_order != INVALID_VEH_ORDER_ID && to_order <= num_orders) { // ..over an existing order.
					this->order_over = to_order;
					this->SetWidgetDirty(widget);
				} else if (from_order != to_order && this->order_over != INVALID_VEH_ORDER_ID) { // ..outside of the order list.
					this->order_over = INVALID_VEH_ORDER_ID;
					this->SetWidgetDirty(widget);
				}
			}
		}
	}

	void OnDragDrop(Point pt, WidgetID widget) override
	{
		switch (widget) {
			case WID_O_ORDER_LIST: {
				const VehicleOrderID from_order = this->OrderGetSel();
				const VehicleOrderID to_order = this->GetOrderFromPt(pt.y);
				const VehicleOrderID num_orders = this->GetNumOrders();

				if (this->GetCompany() != _local_company) break;
				if (!(from_order == to_order || from_order == INVALID_VEH_ORDER_ID || from_order > num_orders || to_order == INVALID_VEH_ORDER_ID || to_order > num_orders) &&
						Command<Commands::MoveR3RLooseOrder>::Post(STR_ERROR_CAN_T_MOVE_THIS_ORDER, this->schedule.base(), from_order, to_order, 1)) {
					this->selected = -1;
					this->UpdateButtonStates();
					this->SetDirty();
				}
				if (this->drag_selected && from_order == to_order && from_order < num_orders &&
						EuclideanDistanceSquared(pt, this->drag_start_pt) <= 40 && (MicrosecondsRealtimeTicks() - this->drag_start_time_us) < 250000) {
					const Order *const order = (this->GetSchedule() != nullptr) ? this->GetSchedule()->GetOrderAt(from_order) : nullptr;
					if (order != nullptr && order->IsType(OT_LABEL) && order->GetLabelSubType() == OLST_TEXT) {
						if (this->IsWidgetActiveInLayout(WID_O_TEXT_LABEL)) this->OnClick({}, WID_O_TEXT_LABEL, 1);
					}
				}
				break;
			}

			case WID_O_DELETE:
				if (this->selected >= 0 && this->selected < this->GetNumOrders() && this->GetCompany() == _local_company) {
					Command<Commands::DeleteR3RLooseOrder>::Post(STR_ERROR_CAN_T_DO_THIS, this->schedule.base(), static_cast<uint16_t>(this->selected));
				}
				break;
		}

		ResetObjectToPlace();

		if (this->order_over != INVALID_VEH_ORDER_ID) {
			/* End of drag-and-drop, hide dragged order destination highlight. */
			this->order_over = INVALID_VEH_ORDER_ID;
			this->SetWidgetDirty(WID_O_ORDER_LIST);
		}
	}

	void OnPlaceObjectAbort() override
	{
		this->placing_goto = false;
		this->placing_goto_couple = false;
		this->placing_departure_via = false;
		this->placing_conditional = false;
		this->placing_conditional_retarget = false;
		/* All modes are also usable without a map placement, so refresh the buttons. */
		this->SetWidgetDirty(WID_O_GOTO);
		this->SetWidgetDirty(WID_O_MGMT_BTN);
		/* Remove drag highlighting if it exists. */
		if (this->order_over != INVALID_VEH_ORDER_ID) {
			this->order_over = INVALID_VEH_ORDER_ID;
			this->SetWidgetDirty(WID_O_ORDER_LIST);
		}
	}

	void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!gui_scope) return;
		const CompanyID company = this->GetCompany();
		this->owner = Company::IsValidID(company) ? company : _local_company;
		const int count = this->GetNumOrders();
		/* R3R (第 610 轮): `selected == count` is the selectable End-of-orders row. */
		if (this->selected > count) this->selected = count;
		this->UpdateButtonStates();
		this->SetDirty();
	}
};

static WindowDesc _r3r_schedule_editor_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "r3r_schedule_editor", 384, 100,
	WindowClass::R3RScheduleEditor, WindowClass::None,
	WindowDefaultFlag::Construction,
	_nested_orders_train_widgets
);

void ShowR3RScheduleEditor(OrderList *ol)
{
	if (ol == nullptr) return;
	if (BringWindowToFrontById(WindowClass::R3RScheduleEditor, ol->index.base()) != nullptr) return;
	new R3RScheduleEditorWindow(_r3r_schedule_editor_desc, ol->index.base());
}

void CcInsertOrder(const CommandCost &result, const InsertOrderCmdData &data)
{
	if (!result.Succeeded()) return;

	auto pos = result.GetResultData<VehicleOrderID>();
	if (!pos.has_value()) return;

	OrdersWindow *w = dynamic_cast<OrdersWindow *>(FindWindowById(WindowClass::VehicleOrders, data.veh));
	if (w == nullptr) return;

	w->ScrollTowardsOrder(*pos);
}

void CcInsertOrdersFromVehicle(const CommandCost &result, VehicleID veh_dst, VehicleID veh_src, VehicleOrderID insert_pos)
{
	if (!result.Succeeded()) return;

	OrdersWindow *w = dynamic_cast<OrdersWindow *>(FindWindowById(WindowClass::VehicleOrders, veh_dst));
	if (w == nullptr) return;

	w->ScrollTowardsOrder(insert_pos);
}

/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file order_widget.h Types related to the order widgets. */

#ifndef WIDGETS_ORDER_WIDGET_H
#define WIDGETS_ORDER_WIDGET_H

#include "../cargo_type.h"

/** Widgets of the #OrdersWindow class. */
enum OrderWidgets : WidgetID {
	WID_O_CAPTION,                   ///< Caption of the window.
	WID_O_TIMETABLE_VIEW,            ///< Toggle timetable view.
	WID_O_ORDER_LIST,                ///< Order list panel.
	WID_O_SCROLLBAR,                 ///< Order list scrollbar.
	WID_O_SKIP,                      ///< Skip current order.
	WID_O_SKIP_BACK,                 ///< R3R: skip back to the previous order.
	WID_O_MGMT_BTN,                  ///< Management button.
	WID_O_MGMT_LIST_BTN,             ///< Management list button.
	WID_O_DELETE,                    ///< Delete selected order.
	WID_O_STOP_SHARING,              ///< Stop sharing orders.
	WID_O_NON_STOP,                  ///< Goto non-stop to destination.
	WID_O_DEPOT_UNBUNCHING,          ///< Toggle unbunching.
	WID_O_GOTO,                      ///< Goto destination.
	WID_O_FULL_LOAD,                 ///< Select full load.
	WID_O_UNLOAD,                    ///< Select unload.
	WID_O_REFIT,                     ///< Select refit.
	WID_O_DEPOT_ACTION,              ///< Dropdown to select the depot action (stop, service if needed, unbunch).
	WID_O_REFIT_DROPDOWN,            ///< Open refit options.
	WID_O_REVERSE,                   ///< Select waypoint reverse type
	WID_O_COND_VARIABLE,             ///< Choose condition variable.
	WID_O_COND_COMPARATOR,           ///< Choose condition type.
	WID_O_COND_VALUE,                ///< Choose condition value.
	WID_O_COND_CARGO,                ///< Choose condition cargo.
	WID_O_COND_AUX_CARGO,            ///< Choose condition cargo.
	WID_O_COND_SLOT,                 ///< Choose condition slot.
	WID_O_COND_SLOT_GROUP,           ///< Choose condition slot group.
	WID_O_COND_COUNTER,              ///< Choose condition counter.
	WID_O_COND_TIME_DATE,            ///< Choose time/date value.
	WID_O_COND_TIMETABLE,            ///< Choose timetable value.
	WID_O_COND_SCHED_SELECT,         ///< Choose scheduled dispatch schedule.
	WID_O_COND_SCHED_VALUE,          ///< Choose scheduled dispatch value.
	WID_O_COND_AUX_VIA,              ///< Condition via button.
	WID_O_COND_SCHED_TEST,           ///< Choose scheduled dispatch test.
	WID_O_COND_AUX_STATION,          ///< Condition station button.
	WID_O_COND_AUX_REFIT_MODE,       ///< Condition refit mode button.
	WID_O_SLOT,                      ///< Choose slot to try acquire/release.
	WID_O_COUNTER_OP,                ///< Choose counter operation.
	WID_O_CHANGE_COUNTER,            ///< Choose counter to change.
	WID_O_COUNTER_VALUE,             ///< Choose counter value.
	WID_O_TEXT_LABEL,                ///< Choose text label.
	WID_O_DEPARTURE_VIA_TYPE,        ///< Choose departure board via subtype.
	WID_O_R3R_YARD,                  ///< R3R: choose the destination yard of a station order (whole station, or any yard of the destination station).
	WID_O_COUPLE_SIDE,               ///< R3R: choose which side of the coupled train to attach to (front = [this][target], rear = [target][this]).
	WID_O_COUPLE_TEMP_GROUP,         ///< R3R: choose the couple group a GOTO_COUPLE order temporarily joins while it runs.
	WID_O_COUPLE_PREP_PAIR,          ///< R3R (round 581): mark a coupling order to start looking for its pair after an earlier order.
	WID_O_COUPLE_RECOUPLE_RUN,       ///< R3R (round 619): toggle the "run reconnected with the coupled train" attribute of a coupling order.
	WID_O_R3R_SEPARATION,            ///< R3R: toggle the auto separation marker of a station order (KI-575).
	WID_O_SEL_COND_VALUE,            ///< Widget for conditional value or conditional cargo type.
	WID_O_SEL_COND_AUX,              ///< Widget for auxiliary conditional cargo type. WID_O_SEL_COND_AUX... IDs must be sequential.
	WID_O_SEL_COND_AUX2,             ///< Widget for auxiliary conditional via button.
	WID_O_SEL_COND_AUX3,             ///< Widget for auxiliary conditional station button.
	WID_O_SEL_COND_AUX4,             ///< Widget for auxiliary conditional refit mode button.
	WID_O_SEL_MGMT,                  ///< Widget for management buttons.
	WID_O_SEL_TOP_LEFT,              ///< #NWID_SELECTION widget for left part of the top row of the 'your train' order window.
	WID_O_SEL_TOP_MIDDLE,            ///< #NWID_SELECTION widget for middle part of the top row of the 'your train' order window.
	WID_O_SEL_TOP_RIGHT,             ///< #NWID_SELECTION widget for right part of the top row of the 'your train' order window.
	WID_O_SEL_NON_STOP,              ///< #NWID_SELECTION widget to show or completely hide the 'non-stop' button of the top row.
	WID_O_SEL_TOP_ROW_GROUNDVEHICLE, ///< #NWID_SELECTION widget for the top row of the 'your train' order window.
	WID_O_SEL_TOP_ROW,               ///< #NWID_SELECTION widget for the top row of the 'your non-trains' order window.
	WID_O_SEL_TOP_YARD,              ///< R3R: #NWID_SELECTION widget to show/hide the destination yard / couple side dropdown of the top row.
	WID_O_SEL_BOTTOM_MIDDLE,         ///< #NWID_SELECTION widget for the middle part of the bottom row of the 'your train' order window.
	WID_O_SEL_SHARED,                ///< #NWID_SELECTION widget for WID_O_SHARED_ORDER_LIST and WID_O_ADD_VEH_GROUP
	WID_O_SHARED_ORDER_LIST,         ///< Open list of shared vehicles.
	WID_O_ADD_VEH_GROUP,             ///< Add single vehicle to new group button.
	WID_O_SEL_OCCUPANCY,             ///< #NWID_SELECTION widget for the occupancy list panel.
	WID_O_OCCUPANCY_LIST,            ///< Occupancy list panel.
	WID_O_OCCUPANCY_TOGGLE,          ///< Toggle display of occupancy measures.
	WID_O_SEL_OCCUPANCY_TOGGLE,      ///< R3R (round 427, KI-618): #NWID_SELECTION widget holding #WID_O_OCCUPANCY_TOGGLE, so a window without a vehicle can hide the button completely.
	WID_O_R3R_SCHED_ACTION,          ///< R3R (round 629): leave assigned schedule / manually assign schedule button.
	WID_O_SEL_R3R_SCHED_ACTION,      ///< R3R (round 629): #NWID_SELECTION holding the R3R schedule action button or an empty spacer.
};

/** Widgets of the #R3RScheduleEditorWindow class (R3R, round 421, C-8 / E-2). */
enum R3RScheduleEditorWidgets : WidgetID {
	WID_R3RSE_CAPTION,     ///< Caption of the window.
	WID_R3RSE_ORDER_LIST,  ///< Order list panel.
	WID_R3RSE_SCROLLBAR,   ///< Order list scrollbar.
	WID_R3RSE_ADD,         ///< Add an order behind the selected one (or at the end).
	WID_R3RSE_DELETE,      ///< Delete the selected order.
	WID_R3RSE_DUPLICATE,   ///< Duplicate the selected order.
	WID_R3RSE_MOVE_UP,     ///< Move the selected order one position towards the front.
	WID_R3RSE_MOVE_DOWN,   ///< Move the selected order one position towards the back.

	/* R3R (round 424, C-6 stage A): per-order parameter editing, mirroring the
	 * corresponding widgets of the regular orders window. */
	WID_R3RSE_LOAD,               ///< Load mode dropdown.
	WID_R3RSE_UNLOAD,             ///< Unload mode dropdown.
	WID_R3RSE_NON_STOP,           ///< Non-stop dropdown (repeated in the station, depot and waypoint planes).
	WID_R3RSE_DEPOT_ACTION,       ///< Depot action dropdown.
	WID_R3RSE_COUPLE_SIDE,        ///< Couple side dropdown.
	WID_R3RSE_COUPLE_TEMP_GROUP,  ///< Temporary couple group dropdown (repeated in the two coupling planes).
	WID_R3RSE_YARD,               ///< Destination yard dropdown.
	WID_R3RSE_SEPARATION,         ///< Separation marker dropdown.
	WID_R3RSE_DECOUPLE_BOUNDARY,  ///< Decouple segment boundary dropdown.
	WID_R3RSE_SEL_PARAMS,         ///< Selection holding one parameter row per order type.
};

/** Widgets of the #CargoTypeOrdersWindow class. */
enum CargoTypeOrdersWidgets : WidgetID {
	WID_CTO_CAPTION,                                                            ///< Caption of the window.
	WID_CTO_HEADER,                                                             ///< Window header.
	WID_CTO_CLOSEBTN,                                                           ///< Close button.
	WID_CTO_SET_TO_ALL_LABEL,                                                   ///< 'Set to all' dropdown label
	WID_CTO_SET_TO_ALL_DROPDOWN,                                                ///< 'Set to all' dropdown
	WID_CTO_CARGO_ROW_FIRST,                                                    ///< First cargo type order row.
	WID_CTO_CARGO_ROW_LAST = WID_CTO_CARGO_ROW_FIRST + NUM_CARGO - 1,           ///< Last cargo type order row.
	WID_CTO_CARGO_LABEL_FIRST,                                                  ///< First cargo label.
	WID_CTO_CARGO_LABEL_LAST = WID_CTO_CARGO_LABEL_FIRST + NUM_CARGO - 1,       ///< Last cargo label.
	WID_CTO_CARGO_DROPDOWN_FIRST,                                               ///< First order dropdown.
	WID_CTO_CARGO_DROPDOWN_LAST = WID_CTO_CARGO_DROPDOWN_FIRST + NUM_CARGO - 1, ///< Last order dropdown.
	WID_CTO_SELECT,                                                             ///< Right column select panel
};

#endif /* WIDGETS_ORDER_WIDGET_H */

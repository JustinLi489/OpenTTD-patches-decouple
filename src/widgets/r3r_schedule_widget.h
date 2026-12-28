/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file r3r_schedule_widget.h Widgets of the R3R schedule pool window (pure ASCII on purpose, see KI-584). */

#ifndef WIDGETS_R3R_SCHEDULE_WIDGET_H
#define WIDGETS_R3R_SCHEDULE_WIDGET_H

/** Widgets of the #R3RSchedulePoolWindow class. */
enum R3RScheduleWidgets : WidgetID {
	WID_SCHED_CAPTION,        ///< Caption of the window.
	WID_SCHED_LIST,           ///< List of every schedule in this savegame.
	WID_SCHED_SCROLLBAR,      ///< Scrollbar of the schedule list.
	WID_SCHED_NEW,            ///< Create an empty loose (ownerless) schedule right away.
	WID_SCHED_RENAME,         ///< Rename the selected schedule.
	WID_SCHED_EDIT,           ///< Open the order window of the selected schedule.
	WID_SCHED_PREVIEW_SELF,   ///< R3R (round 653): list the segments whose own schedule is the selected schedule.
	WID_SCHED_PREVIEW_ASSIGNED, ///< R3R (round 653): list the segments assigned the selected schedule by the dispatch pool.
	WID_SCHED_PUBLIC,         ///< Publish the selected schedule (other companies may use it).
	WID_SCHED_DELETE,         ///< Delete the selected loose schedule from the pool.
	WID_SCHED_ASSIGN,         ///< Open the picker which points one of our trains at the selected schedule.
	WID_SCHED_HINT,           ///< Permanent explanation of the assignment semantics.
};

/** Widgets of the #R3RScheduleUsersWindow class (round 653: segments using a schedule). */
enum R3RScheduleUsersWidgets : WidgetID {
	WID_SCHED_U_CAPTION,   ///< Caption of the window.
	WID_SCHED_U_LIST,      ///< List of matching segments.
	WID_SCHED_U_SCROLLBAR, ///< Scrollbar of the list.
};

/** Widgets of the #R3RScheduleAssignWindow class (the train picker of "Assign"). */
enum R3RScheduleAssignWidgets : WidgetID {
	WID_SCHED_AS_CAPTION,     ///< Caption of the window.
	WID_SCHED_AS_LIST,        ///< List of our trains with their images.
	WID_SCHED_AS_SCROLLBAR,   ///< Scrollbar of the train list.
};

/** Widgets of the #R3RScheduleGlobalWindow class (round 610: preview of all companies' schedules). */
enum R3RScheduleGlobalWidgets : WidgetID {
	WID_SCHED_G_CAPTION,   ///< Caption of the window.
	WID_SCHED_G_LIST,      ///< List of all schedules of all companies.
	WID_SCHED_G_SCROLLBAR, ///< Scrollbar of the list.
};

/** Widgets of the #R3RGlobalPreviewWindow class (round 610: chooser for the global previews). */
enum R3RGlobalPreviewWidgets : WidgetID {
	WID_GP_CAPTION,       ///< Caption of the window.
	WID_GP_COUPLE_GROUPS, ///< Open the preview of all companies' couple groups.
	WID_GP_SCHEDULES,     ///< Open the preview of all companies' schedules.
};

#endif /* WIDGETS_R3R_SCHEDULE_WIDGET_H */

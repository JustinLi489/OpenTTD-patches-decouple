/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file linkgraphjob.cpp Definition of link graph job classes used for cargo distribution. */

#include "../stdafx.h"
#include "../core/pool_func.hpp"
#include "../window_func.h"
#include "linkgraphjob.h"
#include "linkgraphschedule.h"
#include <chrono> // R3R (第 598 轮): read-only timing of the main-thread join.

#include "../safeguards.h"

/* Initialize the link-graph-job-pool */
LinkGraphJobPool _link_graph_job_pool("LinkGraphJob");
INSTANTIATE_POOL_METHODS(LinkGraphJob)

/* R3R (S2, round 606): the "in-between stop" penalty is proportional to the travel time of
 * the edge instead of a fixed day. A traveller who stays on the same vehicle through a stop
 * pays TravelTime * k / 100 extra, so the whole path costs total * (1 + k/100).
 * Rationale: a fixed DAY_TICKS doubled the cost of any short hop (a slow train between close
 * stations), which made the graph refuse every route with an intermediate stop, while it was
 * barely noticeable on long fast lines. It also silently shrank with the day length setting.
 * k = 0 removes the penalty entirely; k = 100 doubles the cost of every in-between stop.
 * NOTE: hard-coded for now; promote to LinkGraphSettings if play-testing asks for a knob. */
static constexpr uint R3R_LINKGRAPH_STOP_PENALTY_PERCENT = 10;

/**
 * Static instance of an invalid path.
 * Note: This instance is created on task start.
 *       Lazy creation on first usage results in a data race between the CDist threads.
 */
/* static */ Path *Path::invalid_path = new Path(INVALID_NODE, true);

static ScaledTickCounter GetLinkGraphJobJoinTick(uint duration_multiplier)
{
	ScaledTickCounter ticks = (_settings_game.linkgraph.recalc_time * DAY_TICKS * duration_multiplier) / SECONDS_PER_DAY;
	return ticks + _scaled_tick_counter;
}

/**
 * Create a link graph job from a link graph. The link graph will be copied so
 * that the calculations don't interfere with the normal operations on the
 * original. The job is immediately started.
 * @param index Index into the LinkGraphJob pool.
 * @param orig Original LinkGraph to be copied.
 */
LinkGraphJob::LinkGraphJob(LinkGraphJobID index, const LinkGraph &orig, uint duration_multiplier) :
		PoolItemBase(index),
		/* Copying the link graph here also copies its index member.
		 * This is on purpose. */
		link_graph(orig),
		settings(_settings_game.linkgraph),
		join_tick(GetLinkGraphJobJoinTick(duration_multiplier)),
		start_tick(_scaled_tick_counter),
		day_length_factor(::DayLengthFactor()),
		job_completed(false),
		job_aborted(false)
{
}

/**
 * Erase all flows originating at a specific node.
 * @param from StationID to erase flows for.
 */
void LinkGraphJob::EraseFlows(StationID from)
{
	for (NodeID node_id = 0; node_id < this->Size(); ++node_id) {
		(*this)[node_id].Flows().erase(from);
	}
}

void LinkGraphJob::SetJobGroup(std::shared_ptr<LinkGraphJobGroup> group)
{
	this->group = std::move(group);
}

/**
 * Join the calling thread with this job's thread if threading is enabled.
 */
void LinkGraphJob::JoinThread()
{
	if (this->group != nullptr) {
		this->group->JoinThread();
		this->group.reset();
	}
}

/**
 * Join the link graph job thread, if not already joined.
 */
LinkGraphJob::~LinkGraphJob()
{
	this->JoinThread();
}

/**
 * Join the link graph job thread, then merge/apply it.
 */
void LinkGraphJob::FinaliseJob()
{
	this->JoinThread();

	/* If the job has been aborted, the job state is invalid.
	 * This should never be reached, as once the job has been marked as aborted
	 * the only valid job operation is to clear the LinkGraphJob pool. */
	assert(!this->IsJobAborted());

	/* Link graph has been merged into another one. */
	if (!LinkGraph::IsValidID(this->link_graph.index)) return;

	uint16_t size = this->Size();

	/* R3R (第 598 轮): read-only measurement of the main-thread join bill. Swapping
	 * the flow tables in happens here, on the main thread, for every station at
	 * once, and single-player runs this with PerformanceElement::GameLoopLinkGraph
	 * disabled, so it never shows up in the frame graph. sumk counts the entries
	 * walked below (one per origin station), which is what the bill scales with. */
	const auto r3r_fjob_start = std::chrono::steady_clock::now();
	uint64_t r3r_fjob_sumk = 0;

	for (NodeID node_id = 0; node_id < size; ++node_id) {
		Node from = (*this)[node_id];

		/* The station can have been deleted. Remove all flows originating from it then. */
		Station *st = Station::GetIfValid(from.Station());
		if (st == nullptr) {
			this->EraseFlows(from.Station());
			continue;
		}

		/* Link graph merging and station deletion may change around IDs. Make
		 * sure that everything is still consistent or ignore it otherwise. */
		GoodsEntry &ge = st->goods[this->Cargo()];
		if (ge.link_graph != this->link_graph.index || ge.node != node_id) {
			this->EraseFlows(from.Station());
			continue;
		}

		LinkGraph *lg = LinkGraph::Get(ge.link_graph);
		FlowStatMap &flows = from.Flows();
		FlowStatMap &geflows = ge.CreateData().flows;
		r3r_fjob_sumk += geflows.size(); // R3R (第 598 轮): entries the loop below must walk.

		/* R3R: the destination-keyed table cannot express "this edge is gone" or "this
		 * edge is restricted", both of which the origin-keyed table handles below. When
		 * either happens the derived table is dropped and the station keeps using the
		 * native lookup until the next recalculation. */
		bool r3r_dests_usable = true;

		for (Edge &edge : from.GetEdges()) {
			if (edge.Flow() == 0) continue;
			StationID to = (*this)[edge.To()].Station();
			Station *st2 = Station::GetIfValid(to);
			LinkGraph::ConstEdge lg_edge = lg->GetConstEdge(edge.From(), edge.To());
			if (st2 == nullptr || st2->goods[this->Cargo()].link_graph != this->link_graph.index ||
					st2->goods[this->Cargo()].node != edge.To() ||
					lg_edge.LastUpdate() == EconTime::INVALID_DATE) {
				/* Edge has been removed. Delete flows. */
				StationIDVector erased = flows.DeleteFlows(to);
				r3r_dests_usable = false;
				/* Delete old flows for source stations which have been deleted
				 * from the new flows. This avoids flow cycles between old and
				 * new flows. */
				for (StationID station : erased) geflows.erase(station);
			} else if (lg_edge.LastUnrestrictedUpdate() == EconTime::INVALID_DATE) {
				/* Edge is fully restricted. */
				flows.RestrictFlows(to);
				r3r_dests_usable = false;
			}
		}

		/* Swap shares and invalidate ones that are completely deleted. Don't
		 * really delete them as we could then end up with unroutable cargo
		 * somewhere. Do delete them and also reroute relevant cargo if
		 * automatic distribution has been turned off for that cargo. */
		for (FlowStatMap::iterator it(geflows.begin()); it != geflows.end();) {
			FlowStatMap::iterator new_it = flows.find(it->GetOrigin());
			if (new_it == flows.end()) {
				if (_settings_game.linkgraph.GetDistributionType(this->Cargo()) != DistributionType::Manual) {
					if (it->Invalidate()) {
						StationID origin = it->GetOrigin();
						FlowStat shares(StationID::Invalid(), StationID::Invalid(), 1);
						it->SwapShares(shares);
						it = geflows.erase(it);
						for (FlowStat::const_iterator shares_it(shares.begin());
								shares_it != shares.end(); ++shares_it) {
							RerouteCargoFromSource(st, this->Cargo(), origin, shares_it->second, st->index);
						}
					} else {
						++it;
					}
				} else {
					FlowStat shares(StationID::Invalid(), StationID::Invalid(), 1);
					it->SwapShares(shares);
					it = geflows.erase(it);
					for (FlowStat::const_iterator shares_it(shares.begin());
							shares_it != shares.end(); ++shares_it) {
						RerouteCargo(st, this->Cargo(), shares_it->second, st->index);
					}
				}
			} else {
				it->SwapShares(*new_it);
				flows.erase(new_it);
				++it;
			}
		}
		for (FlowStatMap::iterator it(flows.begin()); it != flows.end(); ++it) {
			geflows.insert(std::move(*it));
		}
		geflows.SortStorage();

		/* R3R: publish the destination-keyed counterpart of the table above. Only a
		 * complete table from a job that ran both MCF passes to the end is used;
		 * anything else leaves the station on the native origin-keyed lookup. */
		if (this->r3r_dests_complete && r3r_dests_usable) {
			GoodsEntryData &ged = ge.CreateData();
			ged.dest_flows.Clear();
			FlowStatMap &dests = from.Dests();
			for (FlowStatMap::iterator it(dests.begin()); it != dests.end(); ++it) {
				ged.dest_flows.insert(std::move(*it));
			}
			ged.dest_flows.SortStorage();
			ged.dest_flows_valid = !ged.dest_flows.empty();
		} else {
			ge.R3RInvalidateDestFlows();
		}

		ge.RemoveDataIfUnused();
		InvalidateWindowData(WindowClass::StationView, st->index, this->Cargo());
	}

	Debug(linkgraph, 1, "R3R FJOB graph={} cargo={} stations={} sumk={} us={}",
			this->LinkGraphIndex().base(), (uint)this->Cargo(), (uint)size, r3r_fjob_sumk,
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - r3r_fjob_start).count());
}

/**
 * Initialize the link graph job: Resize nodes and edges and populate them.
 * This is done after the constructor so that we can do it in the calculation
 * thread without delaying the main game.
 */
void LinkGraphJob::Init()
{
	uint size = this->Size();
	this->nodes.resize(size);
	for (uint i = 0; i < size; ++i) {
		this->nodes[i].Init(this->link_graph[i].Supply());
	}

	/* Prioritize the fastest route for passengers, mail and express cargo,
	 * and the shortest route for other classes of cargo.
	 * In-between stops are punished with a 1 tile or 1 day penalty. */
	const bool express = IsLinkGraphCargoExpress(this->Cargo());
	const uint16_t aircraft_link_scale = this->Settings().aircraft_link_scale;

	size_t edge_count = 0;
	for (auto &it : this->link_graph.GetEdges()) {
		if (it.first.first == it.first.second) continue;
		edge_count++;
	}

	this->edges.resize(edge_count);
	size_t start_idx = 0;
	size_t idx = 0;
	NodeID last_from = INVALID_NODE;
	auto flush = [&]() {
		if (last_from == INVALID_NODE) return;
		this->nodes[last_from].edges = { this->edges.data() + start_idx, idx - start_idx };
	};
	for (auto &it : this->link_graph.GetEdges()) {
		if (it.first.first == it.first.second) continue;

		if (it.first.first != last_from) {
			flush();
			last_from = it.first.first;
			start_idx = idx;
		}

		LinkGraph::ConstEdge edge(it.second);

		auto calculate_distance = [&]() {
			return DistanceMaxPlusManhattan((*this)[it.first.first].XY(), (*this)[it.first.second].XY()) + 1;
		};

		uint distance_anno;
		if (express) {
			/* Compute a default travel time from the distance and an average speed of 1 tile/day. */
			const uint32_t travel_time = (edge.TravelTime() != 0) ? edge.TravelTime() : calculate_distance() * DAY_TICKS;
			/* R3R: punish an in-between stop in proportion to the travel time of the edge
			 * (see R3R_LINKGRAPH_STOP_PENALTY_PERCENT). Replaces the former fixed + DAY_TICKS. */
			distance_anno = static_cast<uint>(static_cast<uint64_t>(travel_time) * (100 + R3R_LINKGRAPH_STOP_PENALTY_PERCENT) / 100);
		} else {
			distance_anno = calculate_distance();
		}

		if (edge.LastAircraftUpdate() != EconTime::INVALID_DATE && aircraft_link_scale > 100) {
			distance_anno *= aircraft_link_scale;
			distance_anno /= 100;
		}

		this->edges[idx].InitEdge(it.first.first, it.first.second, edge.Capacity(), distance_anno);
		idx++;
	}
	flush();
}

/**
 * Initialize a Linkgraph job node. The underlying memory is expected to be
 * freshly allocated, without any constructors having been called.
 * @param supply Initial undelivered supply.
 */
void LinkGraphJob::NodeAnnotation::Init(uint supply)
{
	this->undelivered_supply = supply;
	this->received_demand = 0;
}

/**
 * Add this path as a new child to the given base path, thus making this path
 * a "fork" of the base path.
 * @param base Path to fork from.
 * @param cap Maximum capacity of the new leg.
 * @param free_cap Remaining free capacity of the new leg.
 * @param dist Distance of the new leg.
 */
void Path::Fork(Path *base, uint cap, int free_cap, uint dist)
{
	this->capacity = std::min(base->capacity, cap);
	this->free_capacity = std::min(base->free_capacity, free_cap);
	/* R3R (第 629 轮, KI-861): 转车绕远惩罚是大惩罚值，路径距离用饱和加法防溢出。 */
	this->distance = (base->distance > UINT_MAX - dist) ? UINT_MAX : base->distance + dist;
	assert(this->distance > 0);
	if (this->GetParent() != base) {
		this->Detach();
		this->SetParent(base);
		base->num_children++;
	}
	this->origin = base->origin;
}

/**
 * Push some flow along a path and register the path in the nodes it passes if
 * successful.
 * @param new_flow Amount of flow to push.
 * @param job Link graph job this node belongs to.
 * @param max_saturation Maximum saturation of edges.
 * @return Amount of flow actually pushed.
 */
uint Path::AddFlow(uint new_flow, LinkGraphJob &job, uint max_saturation, NodeID dest)
{
	if (this->GetParent() != nullptr) {
		LinkGraphJob::Edge &edge = job[this->GetParent()->node].GetEdgeTo(this->node);
		if (max_saturation != UINT_MAX) {
			uint usable_cap = edge.Capacity() * max_saturation / 100;
			if (usable_cap > edge.Flow()) {
				new_flow = std::min(new_flow, usable_cap - edge.Flow());
			} else {
				return 0;
			}
		}
		new_flow = this->GetParent()->AddFlow(new_flow, job, max_saturation, dest);
		if (this->flow == 0 && new_flow > 0) {
			job[this->GetParent()->node].Paths().push_back(this);
		}
		edge.AddFlow(new_flow);

		/* R3R: record the same flow keyed by final destination. At the parent station,
		 * cargo heading for \a dest continues via this leg's node. This is the only
		 * place that knows both the destination and the actual (capacity-clamped)
		 * amount, so the destination table is built here rather than in FlowMapper,
		 * which only sees legs with all destinations already mixed together. */
		if (dest != INVALID_NODE && new_flow > 0) {
			job[this->GetParent()->node].Dests().AddFlow(job[dest].Station(), job[this->node].Station(), new_flow);
		}
	}
	this->flow += new_flow;
	return new_flow;
}

/**
 * Create a leg of a path in the link graph.
 * @param n Id of the link graph node this path passes.
 * @param source If true, this is the first leg of the path.
 */
Path::Path(NodeID n, bool source) :
	distance(source ? 0 : UINT_MAX),
	capacity(source ? UINT_MAX : 0),
	free_capacity(source ? INT_MAX : INT_MIN),
	flow(0), node(n), origin(source ? n : INVALID_NODE),
	num_children(0), parent_storage(0)
{}


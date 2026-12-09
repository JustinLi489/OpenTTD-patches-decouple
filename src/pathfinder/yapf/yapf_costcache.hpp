/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file yapf_costcache.hpp Caching of segment costs. */

#ifndef YAPF_COSTCACHE_HPP
#define YAPF_COSTCACHE_HPP

#include "yapf_cache.h"
#include "../../core/arena_alloc.hpp"
#include "../../misc/hashtable.hpp"
#include "../../tile_type.h"
#include "../../track_type.h"

/**
 * CYapfSegmentCostCacheNoneT - the formal only yapf cost cache provider that implements
 * PfNodeCacheFetch(). Used when nodes don't have CachedData
 * defined (they don't count with any segment cost caching).
 */
template <class Types>
class CYapfSegmentCostCacheNoneT {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

	/**
	 * Called by YAPF to attach cached or local segment cost data to the given node.
	 * @return \c true if globally cached data were used or \c false if local data was used.
	 */
	inline bool PfNodeCacheFetch(Node &)
	{
		return false;
	}
};

/**
 * CYapfSegmentCostCacheLocalT - the yapf cost cache provider that implements fake segment
 * cost caching functionality for yapf. Used when node needs caching, but you don't want to
 * cache the segment costs.
 */
template <class Types>
class CYapfSegmentCostCacheLocalT
{
public:
	typedef typename Types::Tpf Tpf;              ///< the pathfinder class (derived from THIS class)
	typedef typename Types::NodeList::Item Node;  ///< this will be our node type
	typedef typename Node::Key Key;               ///< key to hash tables
	typedef typename Node::CachedData CachedData;
	typedef typename CachedData::Key CacheKey;
	typedef BumpAllocContainer<CachedData, 1024> LocalCache;

protected:
	LocalCache      m_local_cache;

	/** to access inherited path finder */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/**
	 * Called by YAPF to attach cached or local segment cost data to the given node.
	 *  @return true if globally cached data were used or false if local data was used
	 */
	inline bool PfNodeCacheFetch(Node &n)
	{
		CacheKey key(n.GetKey());
		Yapf().ConnectNodeToCachedData(n, *(m_local_cache.New(key)));
		return false;
	}
};


/**
 * CSegmentCostCacheT - template class providing hash-map and storage (heap)
 *  of Tsegment structures. Each rail node contains pointer to the segment
 *  that contains cached (or non-cached) segment cost information. Nodes can
 *  differ by key type, but they use the same segment type. Segment key should
 *  be always the same (TileIndex + DiagDirection) that represent the beginning
 *  of the segment (origin tile and exit-dir from this tile).
 *  Different CYapfCachedCostT types can share the same type of CSegmentCostCacheT.
 *  Look at CYapfRailSegment (yapf_node_rail.hpp) for the segment example
 */
template <class Tsegment>
struct CSegmentCostCacheT : public CSegmentCostCacheBase {
	using Key = typename Tsegment::Key; ///< key to hash table

	HashTable<Tsegment> map;
	BumpAllocContainer<Tsegment, 1024> heap;

	inline CSegmentCostCacheT() {}

	/** flush (clear) the cache */
	inline void Flush()
	{
		this->map.Clear();
		this->heap.clear();
	}

	inline Tsegment &Get(Key &key, bool *found)
	{
		Tsegment *item = this->map.Find(key);
		if (item == nullptr) {
			*found = false;
			item = this->heap.New(key);
			this->map.Push(*item);
		} else {
			*found = true;
		}
		return *item;
	}
};

/**
 * CYapfSegmentCostCacheGlobalT - the yapf cost cache provider that adds the segment cost
 *  caching functionality to yapf. Using this class as base of your will provide the global
 *  segment cost caching services for your Nodes.
 */
template <class Types>
class CYapfSegmentCostCacheGlobalT : public CYapfSegmentCostCacheLocalT<Types> {
public:
	typedef CYapfSegmentCostCacheLocalT<Types> Tlocal;
	typedef typename Types::Tpf Tpf;             ///< the pathfinder class (derived from THIS class)
	typedef typename Types::NodeList::Item Node; ///< this will be our node type
	typedef typename Node::Key Key;              ///< key to hash tables
	typedef typename Node::CachedData CachedData;
	typedef typename CachedData::Key CacheKey;
	typedef CSegmentCostCacheT<CachedData> Cache;

protected:
	Cache &global_cache;

	inline CYapfSegmentCostCacheGlobalT() : global_cache(stGetGlobalCache()) {};

	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

	static inline Cache &stGetGlobalCache()
	{
		static int last_rail_change_counter = 0;
		static Cache C;

		/* delete the cache sometimes... */
		if (last_rail_change_counter != Cache::s_rail_change_counter) {
			last_rail_change_counter = Cache::s_rail_change_counter;
			C.Flush();
		}
		return C;
	}

public:
	/**
	 * Called by YAPF to attach cached or local segment cost data to the given node.
	 * @param n The node to get the cache for.
	 * @return \c true if globally cached data were used or \c false if local data was used
	 */
	inline bool PfNodeCacheFetch(Node &n)
	{
		/* R3R（第 579 轮, KI-818）：挂接寻路**完全不碰**全局段成本缓存。
		 *
		 * 玩家口径（2026-12-10）：快照必须与"普通寻路答案本""移动闭塞虚预留"完全
		 * 无关。全局段缓存是同一条：它是**所有车辆、所有 tick 共享**的
		 * `stGetGlobalCache()`，只在轨道布局/信号变化时整体 flush。
		 *
		 * 旧写法只在读侧关掉它（`yapf_costrail.hpp` 的 `is_cached_segment`），写侧照旧
		 * 落进全局缓存：挂接寻路把会合点（站台外的接近轨）钉成段末并标
		 * `EndSegmentReason::Station`，而该原因在 `ESRF_CACHED_MASK` 里 ⇒ 之后**任何**
		 * 车辆的寻路经过同一段轨道都会读到"在会合点就结束"的假段，
		 * 配对锁早已销毁、残留却还在，表现为该方向"找不到路线"或预留只铺到会合点前。
		 *
		 * 这里在**取缓存**这一步就回落到局部缓存，于是挂接寻路的段既不读也不写全局
		 * 缓存，截断效应随寻路对象一起消失 —— 生命周期重新等于配对锁。
		 * 代价仅为挂接寻路失去段复用，普通寻路逐字不变。 */
		if (Yapf().R3RMeetActive()) return Tlocal::PfNodeCacheFetch(n);

		if (!Yapf().CanUseGlobalCache(n)) {
			return Tlocal::PfNodeCacheFetch(n);
		}
		CacheKey key(n.GetKey());
		bool found;
		CachedData &item = this->global_cache.Get(key, &found);
		Yapf().ConnectNodeToCachedData(n, item);
		return found;
	}
};

#endif /* YAPF_COSTCACHE_HPP */

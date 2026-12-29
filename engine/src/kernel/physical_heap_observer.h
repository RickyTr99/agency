/**
 * @file        kernel/physical_heap_observer.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

namespace rex::kernel {

/** Called by a physical heap between the changes to its parent heap and to itself. */
using PhysicalHeapObserver = void (*)();

/**
 * Replaces the observer that PhysicalHeap Release, Decommit and Protect call between the changes
 * to the parent heap and to the view (Release changes the view first), with the heap locks held.
 *
 * @param observer The observer, or nullptr for none.
 */
void SetPhysicalHeapObserverForTest(PhysicalHeapObserver observer);

}  // namespace rex::kernel

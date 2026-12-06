// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "ContentEditCommands.h"
#include <functional>
#include <vector>

namespace OpenTune {

class UndoManager;

// The single implementation of ContentEditCommands::commitMultiContentUndoable().
// Content owners call it with their own undo manager and edit-completed
// notification; see the interface comment for the contract. Message thread only.
//
// Steps: drop entries with empty W and N; refuse repeated or invalid keys; read
// every content and check every expectedNotesRevision before anything is applied;
// then, inside one ContentEditBatchScope, commit each entry without pushing undo
// and build its PianoRollEditAction; on a failure undo the already applied actions
// in reverse order. Finally push all actions with one addActions() and notify each
// key once.
ContentMultiCommitResult runMultiContentCommit(
    ContentEditCommands& commands,
    UndoManager& undoManager,
    std::vector<ContentMultiCommitEntry> entries,
    const juce::String& description,
    const std::function<void(ContentKey)>& notifyEditCompleted);

} // namespace OpenTune

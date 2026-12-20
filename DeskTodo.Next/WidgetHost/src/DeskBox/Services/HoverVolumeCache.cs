using DeskBox.Platform;

namespace DeskBox.Services;

// Hover probes are advisory. A final transfer always performs a fresh
// check with its own budget, even when the destination is unchanged.
internal sealed class HoverVolumeCache
{
    private sealed record Entry(IReadOnlyList<string> Paths, string Folder, long Until, bool Same);
    private volatile Entry? _entry;

    internal void Clear() => _entry = null;

    internal bool Resolve(IReadOnlyList<string> paths, string folder, TimeSpan budget)
    {
        if (paths.Count == 0 || budget != PathOriginClassifier.DefaultHoverProbeBudget)
            return PathOriginClassifier.AreAllOnSameVolume(paths, folder, budget);

        // NativeDropTarget creates immutable path snapshots per gesture.
        var cached = _entry;
        if (cached is not null && ReferenceEquals(cached.Paths, paths) &&
            Environment.TickCount64 < cached.Until &&
            string.Equals(cached.Folder, folder, StringComparison.Ordinal))
            return cached.Same;

        bool same = PathOriginClassifier.AreAllOnSameVolume(paths, folder, budget);
        _entry = new Entry(paths, folder, Environment.TickCount64 + 250, same);
        return same;
    }
}

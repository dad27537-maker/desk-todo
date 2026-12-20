namespace DeskBox.Services;

public static class StartupServiceFactory
{
    public static IStartupService Create(AppDistributionService distribution, SettingsService? settingsService = null)
    {
#if DESKBOX_STORE
        _ = distribution;
        _ = settingsService;
        return new StoreStartupService();
#else
        string owner = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "DeskTodo.Next.exe"));
        if (File.Exists(owner)) return new DeskTodoStartupService(owner);
        var effective = distribution ?? AppDistributionService.Current;
        return effective.IsMicrosoftStore || effective.IsStorePackageIdentity
            ? new StoreStartupService()
            : new DirectStartupService(settingsService);
#endif
    }
}

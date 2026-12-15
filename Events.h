// Included in the tray's anonymous namespace. Start and Stop run on the MTA worker.
struct DeviceEvents
{
    struct Target
    {
        std::mutex mutex;
        HWND window{};
        bool ready{};

        void Changed()
        {
            std::lock_guard lock(mutex);
            if (ready && window) PostMessageW(window, devicesChangedMessage, 0, 0);
        }
    };

    struct Subscription
    {
        DeviceWatcher watcher{nullptr};
        std::shared_ptr<Target> target;

        template<class Factory>
        void Start(HWND window, Factory create) noexcept
        {
            try
            {
                watcher = create();
                target = std::make_shared<Target>();
                target->window = window;
                // A connected-only selector makes connection changes enter/leave
                // the result set. Ignore ordinary property changes such as RSSI.
                auto changed = [state = target](auto const&, auto const&) { state->Changed(); };
                watcher.Added(changed);
                watcher.Removed(changed);
                watcher.Updated([](auto const&, auto const&) {});
                watcher.EnumerationCompleted([state = target](auto const&, auto const&) {
                    std::lock_guard lock(state->mutex);
                    state->ready = true;
                });
                watcher.Start();
            }
            catch (...) { Stop(); } // Polling remains available if a provider fails.
        }

        void Stop() noexcept
        {
            // Stop is asynchronous. Invalidate this generation before requesting
            // shutdown so even queued callbacks cannot post to a recycled HWND.
            if (auto state = std::move(target))
            {
                std::lock_guard lock(state->mutex);
                state->window = nullptr;
            }
            if (watcher)
            {
                try { watcher.Stop(); } catch (...) {}
                watcher = nullptr;
            }
        }
    };

    Subscription classic, le, receiver;

    void Start(HWND window) noexcept
    {
        Stop();
        classic.Start(window, [] {
            return DeviceInformation::CreateWatcher(
                BluetoothDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected),
                {connectedKey}, DeviceInformationKind::AssociationEndpoint);
        });
        le.Start(window, [] {
            return DeviceInformation::CreateWatcher(
                BluetoothLEDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected),
                {connectedKey}, DeviceInformationKind::AssociationEndpoint);
        });
        receiver.Start(window, [] {
            return DeviceInformation::CreateWatcher(HidDevice::GetDeviceSelector(0x01c0, 1, 0x03f0, 0x06be));
        });
    }

    void Stop() noexcept
    {
        classic.Stop();
        le.Stop();
        receiver.Stop();
    }

    ~DeviceEvents() { Stop(); }
};

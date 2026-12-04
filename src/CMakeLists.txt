set(app_sources
    "main.cpp"
    "AppSettings.cpp"
    "PowerCryptoGuards.cpp"
    "Elements/SasDialog.cpp"
    "Hardware/DisplayAndKeypad.cpp"
    "Hardware/T9Keypad.cpp"
    "Security/ChatterCrypto.cpp"
    "Security/DiscoveryBeacon.cpp"
    "Security/PairingManager.cpp"
    "Security/PeerKeyStore.cpp"
    "Security/ReliableTransport.cpp"
    "Storage/EncryptedChatStore.cpp"
    "Tasks/RadioCryptoTask.cpp"
    "Tasks/UiPowerTask.cpp"
    "UI/ChatterAppUI.cpp"
)

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "." "../include"
)

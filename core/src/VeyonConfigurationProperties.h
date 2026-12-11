// SPDX-FileCopyrightText: 2016-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QColor>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>

#include "Computer.h"
#include "ComputerListModel.h"
#include "Logger.h"
#include "MonitoringMode.h"
#include "ObjectDirectory.h"
#include "VncConnectionConfiguration.h"
#include "platform/SessionFunctions.h"
#include "platform/UserFunctions.h"

#define FOREACH_VEYON_CORE_CONFIG_PROPERTIES(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::ApplicationVersion, applicationVersion, setApplicationVersion, "ApplicationVersion", "Core", QVariant::fromValue(VeyonCore::ApplicationVersion::Version_4_0), Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), QJsonObject, pluginVersions, setPluginVersions, "PluginVersions", "Core", QVariant(), Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, installationID, setInstallationID, "InstallationID", "Core", QString(), Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, computerStatePollingInterval, setComputerStatePollingInterval, "ComputerStatePollingInterval", "Core", -1, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, secretMigrationVersion, setSecretMigrationVersion, "SecretMigrationVersion", "Core", 0, Configuration::Property::Flag::Hidden)

#define FOREACH_VEYON_VNC_CONNECTION_CONFIG_PROPERTIES(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, useCustomVncConnectionSettings, setUseCustomVncConnectionSettings, "UseCustomSettings", "VncConnection", false, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionThreadTerminationTimeout, setVncConnectionThreadTerminationTimeout, "ThreadTerminationTimeout", "VncConnection", VncConnectionConfiguration::DefaultThreadTerminationTimeout, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionConnectTimeout, setVncConnectionConnectTimeout, "ConnectTimeout", "VncConnection", VncConnectionConfiguration::DefaultConnectTimeout, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionReadTimeout, setVncConnectionReadTimeout, "ReadTimeout", "VncConnection", VncConnectionConfiguration::DefaultReadTimeout, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionRetryInterval, setVncConnectionRetryInterval, "ConnectionRetryInterval", "VncConnection", VncConnectionConfiguration::DefaultConnectionRetryInterval, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionMessageWaitTimeout, setVncConnectionMessageWaitTimeout, "MessageWaitTimeout", "VncConnection", VncConnectionConfiguration::DefaultMessageWaitTimeout, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionFastFramebufferUpdateInterval, setVncConnectionFastFramebufferUpdateInterval, "FastFramebufferUpdateInterval", "VncConnection", VncConnectionConfiguration::DefaultFastFramebufferUpdateInterval, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionInitialFramebufferUpdateTimeout, setVncConnectionInitialFramebufferUpdateTimeout, "InitialFramebufferUpdateTimeout", "VncConnection", VncConnectionConfiguration::DefaultInitialFramebufferUpdateTimeout, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionFramebufferUpdateTimeout, setVncConnectionFramebufferUpdateTimeout, "FramebufferUpdateTimeout", "VncConnection", VncConnectionConfiguration::DefaultFramebufferUpdateTimeout, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionSocketKeepaliveIdleTime, setVncConnectionSocketKeepaliveIdleTime, "SocketKeepaliveIdleTime", "VncConnection", VncConnectionConfiguration::DefaultSocketKeepaliveIdleTime, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionSocketKeepaliveInterval, setVncConnectionSocketKeepaliveInterval, "SocketKeepaliveInterval", "VncConnection", VncConnectionConfiguration::DefaultSocketKeepaliveInterval, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncConnectionSocketKeepaliveCount, setVncConnectionSocketKeepaliveCount, "SocketKeepaliveCount", "VncConnection", VncConnectionConfiguration::DefaultSocketKeepaliveCount, Configuration::Property::Flag::Hidden)

#define FOREACH_VEYON_UI_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, uiLanguage, setUiLanguage, "Language", "UI", QString(), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::UiStyle, uiStyle, setUiStyle, "Style", "UI", QVariant::fromValue(VeyonCore::UiStyle::Fusion), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::UiColorScheme, uiColorScheme, setUiColorScheme, "ColorScheme", "UI", QVariant::fromValue(VeyonCore::UiColorScheme::System), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_SERVICE_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, isTrayIconHidden, setTrayIconHidden, "HideTrayIcon", "Service", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, failedAuthenticationNotificationsEnabled, setFailedAuthenticationNotificationsEnabled, "FailedAuthenticationNotifications", "Service", true, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, remoteConnectionNotificationsEnabled, setRemoteConnectionNotificationsEnabled, "RemoteConnectionNotifications", "Service", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, activeSessionModeEnabled, setActiveSessionModeEnabled, "ActiveSession", "Service", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, multiSessionModeEnabled, setMultiSessionModeEnabled, "MultiSession", "Service", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), int, maximumSessionCount, setMaximumSessionCount, "MaximumSessionCount", "Service", 100, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), int, serverConnectionLimit, setServerConnectionLimit, "ServerConnectionLimit", "Service", 128, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, autostartService, setServiceAutostart, "Autostart", "Service", true, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, clipboardSynchronizationDisabled, setClipboardSynchronizationDisabled, "ClipboardSynchronizationDisabled", "Service", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), Veyon::Platform::SessionFunctions::SessionMetaDataContent, sessionMetaDataContent, setSessionMetaDataContent, "SessionMetaDataContent", "Service", QVariant::fromValue(Veyon::Platform::SessionFunctions::SessionMetaDataContent::None), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, sessionMetaDataEnvironmentVariable, setSessionMetaDataEnvironmentVariable, "SessionMetaDataEnvironmentVariable", "Service", QString(), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, sessionMetaDataRegistryKey, setSessionMetaDataRegistryKey, "SessionMetaDataRegistryKey", "Service", QString(), Configuration::Property::Flag::Advanced)

#define FOREACH_VEYON_OBJECT_DIRECTORY_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QUuid, objectDirectoryPlugin, setObjectDirectoryPlugin, "Plugin", "NetworkObjectDirectory", QUuid(), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), int, objectDirectoryUpdateInterval, setObjectDirectoryUpdateInterval, "UpdateInterval", "NetworkObjectDirectory", ObjectDirectory::DefaultUpdateInterval, Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_USER_GROUPS_BACKEND_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QUuid, userGroupsBackend, setUserGroupsBackend, "Backend", "UserGroups", QUuid(), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, useDomainUserGroups, setUseDomainUserGroups, "UseDomainUserGroups", "UserGroups", false, Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_FEATURES_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QStringList, disabledFeatures, setDisabledFeatures, "DisabledFeatures", "Features", QStringList(), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_LOGGING_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), Logger::LogLevel, logLevel, setLogLevel, "LogLevel", "Logging", QVariant::fromValue(Logger::LogLevel::Default), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, logFileSizeLimitEnabled, setLogFileSizeLimitEnabled, "LogFileSizeLimitEnabled", "Logging", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, logFileRotationEnabled, setLogFileRotationEnabled, "LogFileRotationEnabled", "Logging", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, logToStdErr, setLogToStdErr, "LogToStdErr", "Logging", true, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, logToSystem, setLogToSystem, "LogToSystem", "Logging", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, logFileSizeLimit, setLogFileSizeLimit, "LogFileSizeLimit", "Logging", Logger::DefaultFileSizeLimit, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, logFileRotationCount, setLogFileRotationCount, "LogFileRotationCount", "Logging", Logger::DefaultFileRotationCount, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, logFileDirectory, setLogFileDirectory, "LogFileDirectory", "Logging", QLatin1String(Logger::DefaultLogFileDirectory), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_VNC_SERVER_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QUuid, vncServerPlugin, setVncServerPlugin, "Plugin", "VncServer", QUuid(), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_NETWORK_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), int, veyonServerPort, setVeyonServerPort, "VeyonServerPort", "Network", 11100, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, vncServerPort, setVncServerPort, "VncServerPort", "Network", 11200, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, featureWorkerManagerPort, setFeatureWorkerManagerPort, "FeatureWorkerManagerPort", "Network", 11300, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, demoServerPort, setDemoServerPort, "DemoServerPort", "Network", 11400, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, isFirewallExceptionEnabled, setFirewallExceptionEnabled, "FirewallExceptionEnabled", "Network", true, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, localConnectOnly, setLocalConnectOnly, "LocalConnectOnly", "Network", false, Configuration::Property::Flag::Advanced)

// not bound to any configurator widget (hidden keys)
#define FOREACH_VEYON_CONNECTION_LIMIT_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), int, connectionLimitPreAuthMax, setConnectionLimitPreAuthMax, "PreAuthMax", "Network/ConnectionLimit", 32, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, connectionLimitPerIpBurst, setConnectionLimitPerIpBurst, "PerIpBurst", "Network/ConnectionLimit", 10, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, connectionLimitPerIpRefillSeconds, setConnectionLimitPerIpRefillSeconds, "PerIpRefillSeconds", "Network/ConnectionLimit", 6, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, connectionLimitAuthFailureBackoffMaxSeconds, setConnectionLimitAuthFailureBackoffMaxSeconds, "AuthFailureBackoffMaxSeconds", "Network/ConnectionLimit", 300, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, connectionLimitPreAuthTimeoutSeconds, setConnectionLimitPreAuthTimeoutSeconds, "PreAuthTimeoutSeconds", "Network/ConnectionLimit", 10, Configuration::Property::Flag::Hidden)

// TLS modes, peer verification and trust anchors (03-secretstore-config.md §5); for TLS decisions
// read the modes and the IP target policy through TlsConfiguration (fail closed for invalid values,
// the generic accessors return the first enumerator, i.e. Disabled) and the client side through
// TlsClientPolicy::fromConfiguration() (core/src/pki)
#define FOREACH_VEYON_TLS_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::TlsServerMode, tlsServerMode, setTlsServerMode, "ServerMode", "TLS", QVariant::fromValue(VeyonCore::TlsServerMode::Optional), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::TlsClientMode, tlsClientMode, setTlsClientMode, "ClientMode", "TLS", QVariant::fromValue(VeyonCore::TlsClientMode::Prefer), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, tlsCaCertificate, setTlsCaCertificate, "CaCertificate", "TLS", QString(), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QStringList, tlsPinnedFingerprints, setTlsPinnedFingerprints, "PinnedFingerprints", "TLS", QStringList(), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QStringList, tlsRevokedSerials, setTlsRevokedSerials, "RevokedSerials", "TLS", QStringList(), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::TlsIpTargetPolicy, tlsIpTargetPolicy, setTlsIpTargetPolicy, "IpTargetPolicy", "TLS", QVariant::fromValue(VeyonCore::TlsIpTargetPolicy::AcceptCaSignedWithHostname), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::TlsCredentialPolicy, tlsAllowCredentialsOverUnverifiedChannel, setTlsAllowCredentialsOverUnverifiedChannel, "AllowCredentialsOverUnverifiedChannel", "TLS", QVariant::fromValue(VeyonCore::TlsCredentialPolicy::Auto), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, tlsHostCertificateFile, setTlsHostCertificateFile, "HostCertificateFile", "TLS", QString(), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, tlsSniffTimeoutMs, setTlsSniffTimeoutMs, "SniffTimeoutMs", "TLS", 200, Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, tlsEnrollmentPort, setTlsEnrollmentPort, "Port", "TLS/Enrollment", 11010, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), int, tlsEnrollmentCertValidityDays, setTlsEnrollmentCertValidityDays, "CertValidityDays", "TLS/Enrollment", 730, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, tlsEnrollmentAllowMulticastDns, setTlsEnrollmentAllowMulticastDns, "AllowMulticastDns", "TLS/Enrollment", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, tlsEnrollmentAllowReverseDns, setTlsEnrollmentAllowReverseDns, "AllowReverseDns", "TLS/Enrollment", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, tlsEnrollmentSuggestSourceAddressForUnknownHosts, setTlsEnrollmentSuggestSourceAddressForUnknownHosts, "SuggestSourceAddressForUnknownHosts", "TLS/Enrollment", false, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, tlsEnrollmentUrl, setTlsEnrollmentUrl, "Url", "TLS/Enrollment", QString(), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), Configuration::SecretReference, tlsEnrollmentToken, setTlsEnrollmentToken, "Token", "TLS/Enrollment", Configuration::SecretReference::defaultValue(QStringLiteral("tls/enrollmentToken")), Configuration::Property::Flag::Hidden) \
	OP(VeyonConfiguration, VeyonCore::config(), int, tlsEnrollmentRenewBeforeDays, setTlsEnrollmentRenewBeforeDays, "RenewBeforeDays", "TLS/Enrollment", 180, Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::TlsEnrollmentServerNameCheck, tlsEnrollmentServerNameCheck, setTlsEnrollmentServerNameCheck, "ServerNameCheck", "TLS/Enrollment", QVariant::fromValue(VeyonCore::TlsEnrollmentServerNameCheck::Strict), Configuration::Property::Flag::Advanced)

// directory and user-groups broker (04-directory-broker.md §2, §3); read the mode through
// DirectoryBrokerClient::configuredMode() (fail closed for invalid values)
#define FOREACH_VEYON_DIRECTORY_BROKER_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::DirectoryBrokerMode, directoryBrokerMode, setDirectoryBrokerMode, "Mode", "DirectoryBroker", QVariant::fromValue(VeyonCore::DirectoryBrokerMode::Auto), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, directoryBrokerHost, setDirectoryBrokerHost, "Host", "DirectoryBroker", QStringLiteral("localhost"), Configuration::Property::Flag::Advanced)

#define FOREACH_VEYON_DIRECTORIES_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, configurationTemplatesDirectory, setConfigurationTemplatesDirectory, "ConfigurationTemplates", "Directories", QDir::toNativeSeparators(QStringLiteral("%GLOBALAPPDATA%/Config/Templates")), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, userConfigurationDirectory, setUserConfigurationDirectory, "UserConfiguration", "Directories", QDir::toNativeSeparators(QStringLiteral("%APPDATA%/Config")), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, screenshotDirectory, setScreenshotDirectory, "Screenshots", "Directories", QDir::toNativeSeparators(QStringLiteral("%APPDATA%/Screenshots")), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_MASTER_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), int, computerMonitoringUpdateInterval, setComputerMonitoringUpdateInterval, "ComputerMonitoringUpdateInterval", "Master", 1000, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), VncConnectionConfiguration::Quality, computerMonitoringImageQuality, setComputerMonitoringImageQuality, "ComputerMonitoringImageQuality", "Master", QVariant::fromValue(VncConnectionConfiguration::Quality::Medium), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), VncConnectionConfiguration::Quality, remoteAccessImageQuality, setRemoteAccessImageQuality, "RemoteAccessImageQuality", "Master", QVariant::fromValue(VncConnectionConfiguration::Quality::Highest), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), int, computerMonitoringThumbnailSpacing, setComputerMonitoringThumbnailSpacing, "ComputerMonitoringThumbnailSpacing", "Master", 5, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), ComputerListModel::DisplayRoleContent, computerDisplayRoleContent, setComputerDisplayRoleContent, "ComputerDisplayRoleContent", "Master", QVariant::fromValue(ComputerListModel::DisplayRoleContent::UserAndComputerName), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), ComputerListModel::UidRoleContent, computerUidRoleContent, setComputerUidRoleContent, "ComputerUidRoleContent", "Master", QVariant::fromValue(ComputerListModel::UidRoleContent::DirectoryObjectUid), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), ComputerListModel::GridSizingMode, computerMonitoringGridSizingMode, setComputerMonitoringGridSizingMode, "ComputerMonitoringGridSizingMode", "Master", QVariant::fromValue(ComputerListModel::GridSizingMode::FullLengthLabels), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), ComputerListModel::VisibilityMode, computerMonitoringVisibilityMode, setComputerMonitoringVisibilityMode, "ComputerMonitoringVisibilityMode", "Master", QVariant::fromValue(ComputerListModel::VisibilityMode::Normal), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), ComputerListModel::SortOrder, computerMonitoringSortOrder, setComputerMonitoringSortOrder, "ComputerMonitoringSortOrder", "Master", QVariant::fromValue(ComputerListModel::SortOrder::ComputerAndUserName), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), ComputerListModel::AspectRatio, computerMonitoringAspectRatio, setComputerMonitoringAspectRatio, "ComputerMonitoringAspectRatio", "Master", QVariant::fromValue(ComputerListModel::AspectRatio::Auto), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QColor, computerMonitoringBackgroundColor, setComputerMonitoringBackgroundColor, "ComputerMonitoringBackgroundColor", "Master", QColor(Qt::white), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QColor, computerMonitoringTextColor, setComputerMonitoringTextColor, "ComputerMonitoringTextColor", "Master", QColor(Qt::black), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, accessControlForMasterEnabled, setAccessControlForMasterEnabled, "AccessControlForMasterEnabled", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, autoAdjustMonitoringIconSize, setAutoAdjustMonitoringIconSize, "AutoAdjustMonitoringIconSize", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, autoSelectCurrentLocation, setAutoSelectCurrentLocation, "AutoSelectCurrentLocation", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, showCurrentLocationOnly, setShowCurrentLocationOnly, "ShowCurrentLocationOnly", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, allowAddingHiddenLocations, setAllowAddingHiddenLocations, "AllowAddingHiddenLocations", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, expandLocations, setExpandLocations, "ExpandLocations", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, hideLocalComputer, setHideLocalComputer, "HideLocalComputer", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, hideOwnSession, setHideOwnSession, "HideOwnSession", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, hideEmptyLocations, setHideEmptyLocations, "HideEmptyLocations", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, hideComputerFilter, setHideComputerFilter, "HideComputerFilter", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QUuid, computerDoubleClickFeature, setComputerDoubleClickFeature, "ComputerDoubleClickFeature", "Master", QUuid(QStringLiteral("a18e545b-1321-4d4e-ac34-adc421c6e9c8")), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, enforceSelectedModeForClients, setEnforceSelectedModeForClients, "EnforceSelectedModeForClients", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, autoOpenComputerSelectPanel, setAutoOpenComputerSelectPanel, "AutoOpenComputerSelectPanel", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, confirmUnsafeActions, setConfirmUnsafeActions, "ConfirmUnsafeActions", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, showFeatureWindowsOnSameScreen, setShowFeatureWindowsOnSameScreen, "ShowFeatureWindowsOnSameScreen", "Master", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), Computer::NameSource, computerNameSource, setComputerNameSource, "ComputerNameSource", "Master", QVariant::fromValue(Computer::NameSource::Default), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), Veyon::Platform::UserFunctions::UserProperty, guestUserProperty, setGuestUserProperty, "GuestUserProperty", "Master", QVariant::fromValue(Veyon::Platform::UserFunctions::UserProperty::None), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, guestUserValue, setGuestUserValue, "GuestUserValue", "Master", VeyonCore::tr("Guest"), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), MonitoringMode::GuestUserIdentityExtensionType, guestUserIdentityExtensionType, setGuestUserIdentityExtensionType, "GuestUserIdentityExtensionType", "Master", QVariant::fromValue(MonitoringMode::GuestUserIdentityExtensionType::None), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, guestUserIdentityExtensionValue, setGuestUserIdentityExtensionValue, "GuestUserIdentityExtensionValue", "Master", QString{}, Configuration::Property::Flag::Advanced)

#define FOREACH_VEYON_AUTHENTICATION_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), VeyonCore::AuthenticationMethod, authenticationMethod, setAuthenticationMethod, "Method", "Authentication", QVariant::fromValue(VeyonCore::AuthenticationMethod::LogonAuthentication), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_KEY_AUTHENTICATION_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, privateKeyBaseDir, setPrivateKeyBaseDir, "PrivateKeyBaseDir", "Authentication", QDir::toNativeSeparators(QStringLiteral("%GLOBALAPPDATA%/keys/private")), Configuration::Property::Flag::Advanced) \
	OP(VeyonConfiguration, VeyonCore::config(), QString, publicKeyBaseDir, setPublicKeyBaseDir, "PublicKeyBaseDir", "Authentication", QDir::toNativeSeparators(QStringLiteral("%GLOBALAPPDATA%/keys/public")), Configuration::Property::Flag::Advanced)

#define FOREACH_VEYON_ACCESS_CONTROL_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, isAccessRestrictedToUserGroups, setAccessRestrictedToUserGroups, "AccessRestrictedToUserGroups", "AccessControl", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, isAccessControlRulesProcessingEnabled, setAccessControlRulesProcessingEnabled, "AccessControlRulesProcessingEnabled", "AccessControl", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QStringList, authorizedUserGroups, setAuthorizedUserGroups, "AuthorizedUserGroups", "AccessControl", QStringList(), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), QJsonArray, accessControlRules, setAccessControlRules, "AccessControlRules", "AccessControl", QVariant(), Configuration::Property::Flag::Standard)

#define FOREACH_VEYON_LEGACY_CONFIG_PROPERTY(OP) \
	OP(VeyonConfiguration, VeyonCore::config(), QUuid, legacyAccessControlUserGroupsBackend, setLegacyAccessControlUserGroupsBackend, "UserGroupsBackend", "AccessControl", QUuid(), Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyDomainGroupsForAccessControlEnabled, setLegacyDomainGroupsForAccessControlEnabled, "DomainGroupsEnabled", "AccessControl", false, Configuration::Property::Flag::Standard) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyAutoAdjustGridSize, setLegacyAutoAdjustGridSize, "AutoAdjustGridSize", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyOpenComputerManagementAtStart, setLegacyOpenComputerManagementAtStart, "OpenComputerManagementAtStart", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyAutoSwitchToCurrentRoom, setLegacyAutoSwitchToCurrentRoom, "AutoSwitchToCurrentRoom", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyOnlyCurrentRoomVisible, setLegacyOnlyCurrentRoomVisible, "OnlyCurrentRoomVisible", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyManualRoomAdditionAllowed, setLegacyManualRoomAdditionAllowed, "ManualRoomAdditionAllowed", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyEmptyRoomsHidden, setLegacyEmptyRoomsHidden, "EmptyRoomsHidden", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyConfirmDangerousActions, setLegacyConfirmDangerousActions, "ConfirmDangerousActions", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyIsSoftwareSASEnabled, setLegacySoftwareSASEnabled, "SoftwareSASEnabled", "Service", true, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyLocalComputerHidden, setLegacyLocalComputerHidden, "LocalComputerHidden", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), bool, legacyComputerFilterHidden, setLegacyComputerFilterHidden, "ComputerFilterHidden", "Master", false, Configuration::Property::Flag::Legacy) \
	OP(VeyonConfiguration, VeyonCore::config(), int, legacyPrimaryServicePort, setLegacyPrimaryServicePort, "PrimaryServicePort", "Network", 11100, Configuration::Property::Flag::Legacy)

#define FOREACH_VEYON_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_CORE_CONFIG_PROPERTIES(OP) \
	FOREACH_VEYON_VNC_CONNECTION_CONFIG_PROPERTIES(OP) \
	FOREACH_VEYON_UI_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_SERVICE_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_LOGGING_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_OBJECT_DIRECTORY_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_USER_GROUPS_BACKEND_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_FEATURES_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_VNC_SERVER_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_NETWORK_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_CONNECTION_LIMIT_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_TLS_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_DIRECTORY_BROKER_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_DIRECTORIES_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_MASTER_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_AUTHENTICATION_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_KEY_AUTHENTICATION_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_ACCESS_CONTROL_CONFIG_PROPERTY(OP) \
	FOREACH_VEYON_LEGACY_CONFIG_PROPERTY(OP)

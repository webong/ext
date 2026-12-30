namespace Webong.Ext.Desktop.Windows;

/// <summary>The error words of the desktop contracts, numbered as <c>lib/surface</c> numbers them.</summary>
public enum DesktopErrorCode
{
    Invalid = 1,
    Stale,
    Limit,
    Denied,
    Unsupported,
    Timeout,
    Unavailable,
    Canceled,
    NotFocused,
}

public sealed class DesktopException(DesktopErrorCode code, string message) : Exception(message)
{
    public DesktopErrorCode ErrorCode { get; } = code;

    /// <summary>The contract's word for the code.</summary>
    public string Code => ErrorCode switch
    {
        DesktopErrorCode.NotFocused => "not-focused",
        _ when Enum.IsDefined(ErrorCode) => ErrorCode.ToString().ToLowerInvariant(),
        _ => "unavailable",
    };

    /// <summary>The code of a contract's word, <c>unavailable</c> for one the contracts don't have.</summary>
    internal static DesktopErrorCode Of(string word) =>
        Enum.GetValues<DesktopErrorCode>().Where(code => new DesktopException(code, "").Code == word)
            .DefaultIfEmpty(DesktopErrorCode.Unavailable).First();
}

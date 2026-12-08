import csv
from collections import defaultdict

# 1. Read data and group unique strike prices by (symbol, instrument)
grouped_strikes = defaultdict(set)

# Define instrument types we want to ignore
EXCLUDED_INSTRUMENTS = {"FUTSTK"}

with open('options_data.csv', mode='r') as file:
    reader = csv.DictReader(file)
    for row in reader:
        # Skip the row if the instrument matches our exclusion list
        if row['instrument'] in EXCLUDED_INSTRUMENTS:
            continue
            
        # Create a unique key for each symbol and instrument combination
        key = (row['symbol'], row['instrument'])
        
        try:
            # Convert strike price to float and add to our set
            strike = float(row['strike_price'])
            grouped_strikes[key].add(strike)
        except ValueError:
            # Skip rows where strike_price cannot be converted to a number
            continue

# 2. Process gaps and prepare the final results
output_data = []

for (symbol, instrument), strikes_set in grouped_strikes.items():
    # Sort the unique strikes to calculate consecutive differences
    sorted_strikes = sorted(list(strikes_set))
    
    # If there are fewer than 2 strikes, we can't determine a gap
    if len(sorted_strikes) < 2:
        min_gap = "N/A"
    else:
        # Calculate the gap between each consecutive strike price
        gaps = [sorted_strikes[i+1] - sorted_strikes[i] for i in range(len(sorted_strikes) - 1)]
        min_gap = min(gaps)
        
    output_data.append({
        'symbol': symbol,
        'instrument': instrument,
        'min_strike_gap': min_gap
    })

# 3. Write the results out to a new CSV file
fieldnames = ['symbol', 'instrument', 'min_strike_gap']

with open('min_strike_gaps.csv', mode='w', newline='') as file:
    writer = csv.DictWriter(file, fieldnames=fieldnames)
    writer.writeheader()
    writer.writerows(output_data)

print("Minimum strike gaps (excluding FUT/FUTX) successfully logged to 'min_strike_gaps.csv'")